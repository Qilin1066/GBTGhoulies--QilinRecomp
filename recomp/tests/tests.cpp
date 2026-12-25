#include "temp_folder.hpp"
#include "path.hpp"
#include <format>
#include <fstream>
// Self-contained tests: build a tiny synthetic XBE in memory and run the
// loader, decoder, CFG and lifter over it, and exercise the runtime helpers.
// No game files required (runs in CI).
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <iterator>
#include <print>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <future>
#include <tuple>
#include <utility>
#include <vector>
#ifndef _WIN32
#include <sys/wait.h>
#endif

#include "cfg.hpp"
#include "decoder.hpp"
#include "guest.hpp"
#include "identify.hpp"
#include "json.hpp"
#include "game.hpp"
#include "game_file.hpp"
#include "lifter.hpp"
#include "sha256.hpp"
#include "shape.hpp"
#include "vrange.hpp"
#include "xbe.hpp"
#include "xdk_scan.hpp"
#include "xiso.hpp"

using namespace qilin;

namespace {

int failures = 0;
#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            std::println(stderr, "{}:{}: CHECK failed: {}", __FILE__, __LINE__, #cond); \
            ++failures;                                                           \
        }                                                                         \
    } while (0)

void put32(std::vector<uint8_t>& d, size_t o, uint32_t v) { std::memcpy(&d[o], &v, 4); }

constexpr uint32_t kBase = 0x10000;

std::vector<uint8_t> make_xbe() {
    std::vector<uint8_t> d(0x1600, 0);
    std::memcpy(d.data(), "XBEH", 4);
    put32(d, 0x104, kBase);
    put32(d, 0x108, 0x1000);        // size of headers
    put32(d, 0x10C, 0x3000);        // size of image
    put32(d, 0x118, kBase + 0x400); // certificate
    put32(d, 0x11C, 2);             // sections
    put32(d, 0x120, kBase + 0x200); // section headers
    put32(d, 0x128, 0x11000 ^ 0xA8FC57AB);  // entry (retail key)
    put32(d, 0x158, 0x12000 ^ 0x5B6D40B6);  // kernel thunk (retail key)
    auto sect = [&](int i, uint32_t flags, uint32_t va, uint32_t size, uint32_t raw, uint32_t name) {
        const size_t o = 0x200 + size_t(i) * 56;
        put32(d, o + 0, flags);
        put32(d, o + 4, va);
        put32(d, o + 8, size);
        put32(d, o + 12, raw);
        put32(d, o + 16, size);
        put32(d, o + 20, kBase + name);
    };
    sect(0, 6, 0x11000, 0x400, 0x1000, 0x300);
    sect(1, 2, 0x12000, 0x200, 0x1400, 0x308);
    std::memcpy(&d[0x300], ".text", 6);
    std::memcpy(&d[0x308], ".rdata", 7);
    put32(d, 0x400, 0x1D0);  // certificate size
    put32(d, 0x408, 0x4D530053);
    const char16_t title[] = u"T\U0001F600";  // 'T' + a surrogate pair
    std::memcpy(&d[0x40C], title, sizeof title);
    put32(d, 0x1400, 0x80000001);  // kernel thunk table: ordinal 1, terminated

    const uint8_t code[] = {
        // 11000 entry: calls the three test functions
        0xE8, 0x0B, 0x00, 0x00, 0x00,              // 11000 call 11010
        0xE8, 0xF6, 0x00, 0x00, 0x00,              // 11005 call 11100
        0xE8, 0x21, 0x01, 0x00, 0x00,              // 1100A call 11130
        0xC3,                                      // 1100F ret
        // 11010 switch on a dword index, bounded by cmp eax, 2
        0x8B, 0x44, 0x24, 0x04,                    // 11010 mov eax, [esp+4]
        0x83, 0xF8, 0x02,                          // 11014 cmp eax, 2
        0x77, 0x0D,                                // 11017 ja 11026
        0xFF, 0x24, 0x85, 0x40, 0x10, 0x01, 0x00,  // 11019 jmp [4*eax + 0x11040]
        0x31, 0xC0, 0xC3,                          // 11020 xor eax, eax; ret
        0xB0, 0x01, 0xC3,                          // 11023 mov al, 1; ret
        0x83, 0xC8, 0xFF, 0xC3,                    // 11026 or eax, -1; ret
    };
    std::memcpy(&d[0x1000], code, sizeof code);
    put32(d, 0x1040, 0x11020);
    put32(d, 0x1044, 0x11023);
    put32(d, 0x1048, 0x11026);

    // 11100: switch through a byte index table, bounded by `cmp al, 0x83`
    // (an imm8 the decoder sign-extends: the bound must be taken as 0x83).
    const uint8_t sw2[] = {
        0x8A, 0x44, 0x24, 0x04,                    // 11100 mov al, [esp+4]
        0x3C, 0x83,                                // 11104 cmp al, 0x83
        0x77, 0x1A,                                // 11106 ja 11122
        0x0F, 0xB6, 0xC0,                          // 11108 movzx eax, al
        0x0F, 0xB6, 0x88, 0x00, 0x12, 0x01, 0x00,  // 1110B movzx ecx, byte [eax + 0x11200]
        0xFF, 0x24, 0x8D, 0x90, 0x12, 0x01, 0x00,  // 11112 jmp [4*ecx + 0x11290]
        0x31, 0xC0, 0xC3,                          // 11119 xor eax, eax; ret
        0xB8, 0x01, 0x00, 0x00, 0x00,              // 1111C mov eax, 1
        0xC3,                                      // 11121 ret
        0x83, 0xC8, 0xFF, 0xC3,                    // 11122 or eax, -1; ret
    };
    std::memcpy(&d[0x1100], sw2, sizeof sw2);
    for (int k = 0; k < 0x84; ++k) d[0x1200 + size_t(k)] = uint8_t(k & 1);  // byte index table
    put32(d, 0x1290, 0x11119);  // dword table after the 0x84-byte index table
    put32(d, 0x1294, 0x1111C);

    // 11130: an epilogue fragment (pops its own return address)
    d[0x1130] = 0x5B;  // pop ebx
    d[0x1131] = 0xC3;  // ret

    std::memset(&d[0x1298], 0xCC, 0x1400 - 0x1298);  // int3 padding between functions
    // 112A0: reached only through a data pointer. A 16-aligned loop head at
    // 112B0 behind `jmp short` over MSVC alignment filler: a label, not a function.
    const uint8_t loop[] = {
        0x85, 0xC9,                    // 112A0 test ecx, ecx
        0x74, 0x0C,                    // 112A2 jz 112B0
        0xB8, 0x01, 0x00, 0x00, 0x00,  // 112A4 mov eax, 1
        0xEB, 0x05,                    // 112A9 jmp 112B0
        0x8D, 0x49, 0x00,              // 112AB lea ecx, [ecx+0]   (filler)
        0x8B, 0xFF,                    // 112AE mov edi, edi        (filler)
        0x49,                          // 112B0 dec ecx
        0x75, 0xFD,                    // 112B1 jnz 112B0
        0xC3,                          // 112B3 ret
    };
    std::memcpy(&d[0x12A0], loop, sizeof loop);
    put32(d, 0x1410, 0x112A0);  // .rdata: the pointer

    // 112C0: a sum on the x87 stack that never pops: each round pushes one
    // value and frees the one before, so TOP is one lower at the loop's edge.
    const uint8_t turning[] = {
        0xD9, 0x44, 0x24, 0x04,  // 112C0 fld dword ptr [esp+4]
        0xD8, 0xC1,              // 112C4 fadd st0, st1
        0xDD, 0xC1,              // 112C6 ffree st1
        0x49,                    // 112C8 dec ecx
        0x75, 0xF5,              // 112C9 jnz 112C0
        0xC3,                    // 112CB ret
    };
    std::memcpy(&d[0x12C0], turning, sizeof turning);
    put32(d, 0x142C, 0x112C0);
    // C++ EH: FuncInfo at 12040 with one unwind action (funclet 112E0), and the
    // __ehhandler stub at 112D0: mov eax, &FuncInfo; jmp __CxxFrameHandler.
    put32(d, 0x1440, 0x19930520);  // magic
    put32(d, 0x1444, 1);           // maxState
    put32(d, 0x1448, 0x12060);     // pUnwindMap
    put32(d, 0x1460, 0xFFFFFFFF);  // toState
    put32(d, 0x1464, 0x112E0);     // action
    const uint8_t stub[] = {0xB8, 0x40, 0x20, 0x01, 0x00, 0xE9, 0x00, 0x00, 0x00, 0x00};
    std::memcpy(&d[0x12D0], stub, sizeof stub);
    put32(d, 0x12D6, uint32_t(0x11130 - 0x112DA));  // jmp 11130 (stands in for __CxxFrameHandler)
    const uint8_t funclet[] = {0xDF, 0xF1, 0x8D, 0x4D, 0xFC, 0xC3};  // fcomip st1; lea ecx, [ebp-4]; ret
    std::memcpy(&d[0x12E0], funclet, sizeof funclet);

    // 11300: a switch bounded by a register holding a constant, with the bound
    // a block away from the jump; its table is followed directly by another
    // table, which a heuristic scan would run into.
    const uint8_t regbound[] = {
        0x8B, 0x4C, 0x24, 0x04,                    // 11300 mov ecx, [esp+4]
        0xBA, 0x03, 0x00, 0x00, 0x00,              // 11304 mov edx, 3
        0x3B, 0xCA,                                // 11309 cmp ecx, edx
        0x77, 0x11,                                // 1130B ja 1131E
        0x33, 0xC0,                                // 1130D xor eax, eax
        0xFF, 0x24, 0x8D, 0x20, 0x13, 0x01, 0x00,  // 1130F jmp [4*ecx + 0x11320]
        0x40, 0xC3, 0x48, 0xC3, 0x41, 0xC3, 0x49, 0xC3,  // 11316.. four cases
        0xC3,                                      // 1131E ret
    };
    std::memcpy(&d[0x1300], regbound, sizeof regbound);
    put32(d, 0x1320, 0x11316);
    put32(d, 0x1324, 0x11318);
    put32(d, 0x1328, 0x1131A);
    put32(d, 0x132C, 0x1131C);
    // 11340: MSVC's negative-index form: `sub ecx, 4; jb` then
    // jmp [4*ecx + 0x11340] reads the four slots at 11330 (ecx = -4..-1).
    const uint8_t negidx[] = {
        0x8B, 0x4C, 0x24, 0x04,                    // 11340 mov ecx, [esp+4]
        0x83, 0xE9, 0x04,                          // 11344 sub ecx, 4
        0x72, 0x03,                                // 11347 jb 1134C
        0x31, 0xC0, 0xC3,                          // 11349 xor eax, eax; ret
        0xFF, 0x24, 0x8D, 0x40, 0x13, 0x01, 0x00,  // 1134C jmp [4*ecx + 0x11340]
        0xB0, 0x01, 0xC3, 0xB0, 0x02, 0xC3, 0xB0, 0x03, 0xC3, 0xB0, 0x04, 0xC3,  // 11353.. cases
    };
    std::memcpy(&d[0x1340], negidx, sizeof negidx);
    put32(d, 0x1330, 0x11353);
    put32(d, 0x1334, 0x11356);
    put32(d, 0x1338, 0x11359);
    put32(d, 0x133C, 0x1135C);
    put32(d, 0x1414, 0x11300);  // .rdata pointers to both
    put32(d, 0x1418, 0x11340);
    // 11360: backward copy (std; rep movsd; cld), then repe cmpsb feeding jnz.
    const uint8_t strops[] = {
        0xFD,              // 11360 std
        0xF3, 0xA5,        // 11361 rep movsd
        0xFC,              // 11363 cld
        0x33, 0xC0,        // 11364 xor eax, eax  (ZF = 1 if no byte is compared)
        0xF3, 0xA6,        // 11366 repe cmpsb
        0x75, 0x01,        // 11368 jnz 1136B
        0x40,              // 1136A inc eax
        0xC3,              // 1136B ret
    };
    std::memcpy(&d[0x1360], strops, sizeof strops);
    put32(d, 0x141C, 0x11360);
    // 11370: x87: a float function returning in ST0, with fcomip feeding a branch.
    const uint8_t x87[] = {
        0xD9, 0x44, 0x24, 0x04,  // 11370 fld dword ptr [esp+4]
        0xD8, 0x4C, 0x24, 0x08,  // 11374 fmul dword ptr [esp+8]
        0xD9, 0xC0,              // 11378 fld st0
        0xDE, 0xC1,              // 1137A faddp st1, st0
        0xD9, 0xE8,              // 1137C fld1
        0xDF, 0xF1,              // 1137E fcomip st0, st1
        0x76, 0x02,              // 11380 jbe 11384
        0xD9, 0xE0,              // 11382 fchs
        0xC3,                    // 11384 ret
    };
    std::memcpy(&d[0x1370], x87, sizeof x87);
    put32(d, 0x1420, 0x11370);
    // 11390: a C++ exception frame linked into fs:[0] and unlinked again.
    const uint8_t ehframe[] = {
        0x6A, 0xFF,                                // 11390 push -1 (state)
        0x68, 0xD0, 0x12, 0x01, 0x00,              // 11392 push 0x112D0 (__ehhandler stub)
        0x64, 0xA1, 0x00, 0x00, 0x00, 0x00,        // 11397 mov eax, fs:[0]
        0x50,                                      // 1139D push eax
        0x64, 0x89, 0x25, 0x00, 0x00, 0x00, 0x00,  // 1139E mov fs:[0], esp
        0x8B, 0x0C, 0x24,                          // 113A5 mov ecx, [esp]
        0x64, 0x89, 0x0D, 0x00, 0x00, 0x00, 0x00,  // 113A8 mov fs:[0], ecx
        0x64, 0x8B, 0x41, 0x18,                    // 113AF mov eax, fs:[ecx+0x18]
        0x83, 0xC4, 0x0C,                          // 113B3 add esp, 0xC
        0xC3,                                      // 113B6 ret
    };
    std::memcpy(&d[0x1390], ehframe, sizeof ehframe);
    put32(d, 0x1424, 0x11390);
    std::memset(&d[0x13B7], 0xCC, 0x113C0 - 0x113B7);
    // 113C0: instructions the C runtime's hand-written assembly uses.
    const uint8_t crtops[] = {
        0x0F, 0xA4, 0xC2, 0x05,  // 113C0 shld edx, eax, 5
        0x0F, 0xAD, 0xC2,        // 113C4 shrd edx, eax, cl
        0xD1, 0xD8,              // 113C7 rcr eax, 1
        0xE3, 0x03,              // 113C9 jecxz 113CE
        0xF2, 0xAE,              // 113CB repne scasb
        0x90,                    // 113CD nop
        0xD9, 0xFC,              // 113CE frndint
        0xD9, 0xFD,              // 113D0 fscale
        0xD9, 0xE5,              // 113D2 fxam
        0xDB, 0xE2,              // 113D4 fnclex
        0xD9, 0xF0,              // 113D6 f2xm1
        0xDF, 0x7C, 0x24, 0xF8,  // 113D8 fistp qword ptr [esp-8]
        0xDB, 0x6C, 0x24, 0xF8,  // 113DC fld tbyte ptr [esp-8]
        0xDD, 0x74, 0x24, 0x80,  // 113E0 fnsave [esp-0x80]
        0xDD, 0x64, 0x24, 0x80,  // 113E4 frstor [esp-0x80]
        0xDD, 0xD8,              // 113E8 fstp st0
        0xC3,                    // 113EA ret
        // 113EB: returns ZF to its caller (a Conventions::flags_out helper)
        0x85, 0xC0,  // 113EB test eax, eax
        0xC3,        // 113ED ret
        // 113EE: branches on the ZF its caller left (flags_in)
        0x74, 0x01,  // 113EE je 113F1
        0x40,        // 113F0 inc eax
        0xC3,        // 113F1 ret
    };
    std::memcpy(&d[0x13C0], crtops, sizeof crtops);
    put32(d, 0x1428, 0x113C0);
    // 120A0 (in .rdata, after the EH tables; the code section is full):
    // instructions XACT and XGraphics use, lifted by hand in main.
    const uint8_t libops[] = {
        0x66, 0x0F, 0xAF, 0x30,        // 120A0 imul si, word ptr [eax]
        0xC1, 0xC0, 0x05,              // 120A4 rol eax, 5
        0xD3, 0xC9,                    // 120A7 ror ecx, cl
        0x0F, 0x6F, 0x06,              // 120A9 movq mm0, qword ptr [esi]
        0x0F, 0x61, 0xC5,              // 120AC punpcklwd mm0, mm5
        0x0F, 0x7F, 0x07,              // 120AF movq qword ptr [edi], mm0
        0x0F, 0x77,                    // 120B2 emms
        0x0F, 0x2B, 0x07,              // 120B4 movntps xmmword ptr [edi], xmm0
        0xA1, 0x0C, 0x20, 0x80, 0xFE,  // 120B7 mov eax, [0xFE80200C] (the APU's sample counter)
        0x0F, 0xE7, 0x07,              // 120BC movntq qword ptr [edi], mm0
        0xC3,                          // 120BF ret
    };
    std::memcpy(&d[0x14A0], libops, sizeof libops);
    // 12070 (.rdata, lifted by hand in main): x87 stacks whose depth is known
    // only at run time, and a value kept on the stack over a call.
    const uint8_t x87depth[] = {
        0xD9, 0xE8,                    // 12070 fld1: one more each time round
        0x49,                          // 12072 dec ecx
        0x75, 0xFB,                    // 12073 jnz 12070
        0xC3,                          // 12075 ret
        0xD9, 0xFB,                    // 12076 fsincos: pushes only in range
        0xC3,                          // 12078 ret
        0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
        0xD9, 0xE8,                    // 12080 fld1
        0xE8, 0xE9, 0xF2, 0xFF, 0xFF,  // 12082 call 11370 (returns in ST0)
        0xDE, 0xC1,                    // 12087 faddp st1, st0
        0xC3,                          // 12089 ret
    };
    std::memcpy(&d[0x1470], x87depth, sizeof x87depth);
    // 120C0: the bit tests (the C runtime's strpbrk: `bts [esp], eax`).
    const uint8_t bitops[] = {
        0x0F, 0xAB, 0x04, 0x24,              // 120C0 bts dword ptr [esp], eax
        0x0F, 0xA3, 0x04, 0x24,              // 120C4 bt dword ptr [esp], eax
        0x0F, 0xBA, 0x6C, 0x24, 0x04, 0x25,  // 120C8 bts dword ptr [esp+4], 0x25
        0x0F, 0xB3, 0xC8,                    // 120CE btr eax, ecx
        0x0F, 0xBB, 0xC8,                    // 120D1 btc eax, ecx
        0x72, 0x01,                          // 120D4 jb 120D7
        0x40,                                // 120D6 inc eax
        0xC3,                                // 120D7 ret
    };
    std::memcpy(&d[0x14C0], bitops, sizeof bitops);
    // 120E0: x87 operands in .rdata, a read-only section: constants the
    // lifter reads at lift time, but for the kernel thunk table (12000),
    // which the loader fills in.
    const uint8_t rodata[] = {
        0xD9, 0x05, 0xF8, 0x20, 0x01, 0x00,  // 120E0 fld dword ptr [0x120F8]     1.0f
        0xDC, 0x0D, 0xF8, 0x20, 0x01, 0x00,  // 120E6 fmul qword ptr [0x120F8]
        0xD9, 0x05, 0x00, 0x20, 0x01, 0x00,  // 120EC fld dword ptr [0x12000]     a kernel thunk
        0xC3,                                // 120F2 ret
    };
    std::memcpy(&d[0x14E0], rodata, sizeof rodata);
    put32(d, 0x14F8, 0x3F800000);  // 1.0f
    put32(d, 0x14FC, 0x40000000);  // with 1.0f, the double 2.000000473111868
    // 12100: conditions computed by their flags' producers (plan_fusion).
    const uint8_t fused[] = {
        0x38, 0xC8,        // 12100 cmp al, cl
        0x7C, 0x04,        // 12102 jl 12108
        0x85, 0xC0,        // 12104 test eax, eax
        0x7E, 0x05,        // 12106 jle 1210D
        0x0F, 0x9F, 0xC2,  // 12108 setg dl          from the cmp or the test
        0x3B, 0xC1,        // 1210B cmp eax, ecx
        0x76, 0x01,        // 1210D jbe 12110        from the test or this cmp
        0x40,              // 1210F inc eax
        0x83, 0xD0, 0x01,  // 12110 adc eax, 1       CF as a bool, from the test or the cmp
        0x7C, 0x01,        // 12113 jl 12116         from adc: flags as bools
        0x42,              // 12115 inc edx
        0xC3,              // 12116 ret
    };
    std::memcpy(&d[0x1500], fused, sizeof fused);
    // 12120: a small leaf, run inline where it is called and tail-called.
    const uint8_t leafcalls[] = {
        0x8B, 0x41, 0x04,              // 12120 mov eax, [ecx+4]   the leaf
        0x40,                          // 12123 inc eax
        0xC3,                          // 12124 ret
        0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
        0x85, 0xC9,                    // 12130 test ecx, ecx
        0x74, 0xEC,                    // 12132 je 12120           a conditional tail call
        0x8B, 0xCA,                    // 12134 mov ecx, edx
        0xE9, 0xE5, 0xFF, 0xFF, 0xFF,  // 12136 jmp 12120          a tail call
        0xCC, 0xCC, 0xCC, 0xCC, 0xCC,
        0xE8, 0xDB, 0xFF, 0xFF, 0xFF,  // 12140 call 12120
        0x03, 0xC2,                    // 12145 add eax, edx
        0xC3,                          // 12147 ret
    };
    std::memcpy(&d[0x1520], leafcalls, sizeof leafcalls);
    return d;
}


// A synthetic Xbox disc image: a volume descriptor in sector 32 and
// directory tables as binary trees, at `partition` bytes into the image.
struct DiscEntry {
    std::string name;
    uint16_t left, right;  // offsets in the table, in four-byte units (0: none)
    uint32_t sector, size;
    uint8_t attr;
};
void put_dir(std::vector<uint8_t>& img, uint64_t partition, uint32_t sector, const std::vector<std::pair<uint32_t, DiscEntry>>& entries) {
    const size_t base = size_t(partition) + size_t(sector) * 2048;
    std::memset(&img[base], 0xFF, 2048);
    for (auto& [off, e] : entries) {
        uint8_t* p = &img[base + off];
        p[0] = uint8_t(e.left), p[1] = uint8_t(e.left >> 8), p[2] = uint8_t(e.right), p[3] = uint8_t(e.right >> 8);
        std::memcpy(p + 4, &e.sector, 4);
        std::memcpy(p + 8, &e.size, 4);
        p[12] = e.attr;
        p[13] = uint8_t(e.name.size());
        std::memcpy(p + 14, e.name.data(), e.name.size());
    }
}
std::vector<uint8_t> make_disc() {
    const uint64_t partition = 0;
    std::vector<uint8_t> img(40 * 2048, 0);
    uint8_t* vd = &img[32 * 2048];
    std::memcpy(vd, "MICROSOFT*XBOX*MEDIA", 20);
    const uint32_t root_sector = 33, root_size = 2048;
    std::memcpy(vd + 20, &root_sector, 4);
    std::memcpy(vd + 24, &root_size, 4);
    std::memcpy(vd + 2048 - 20, "MICROSOFT*XBOX*MEDIA", 20);
    // Root: "default.xbe" at the tree's root, "audio" (a directory) to its
    // left, "media.dat" (empty) to its right.
    put_dir(img, partition, 33, {{0, {"default.xbe", 8, 16, 36, 5, 0x20}}, {32, {"audio", 0, 0, 34, 2048, 0x10}}, {64, {"media.dat", 0, 0, 0, 0, 0x20}}});
    put_dir(img, partition, 34, {{0, {"Track01.wma", 0, 0, 37, 3, 0x20}}});
    std::memcpy(&img[36 * 2048], "XBEH!", 5);
    std::memcpy(&img[37 * 2048], "wma", 3);
    return img;
}
// The image as a file would give it, with `partition` bytes of zeros before
// it (a full-disc dump's video partition), which are never allocated.
Xiso::ReadFn reader(const std::vector<uint8_t>& img, uint64_t partition = 0) {
    return [&img, partition](uint64_t off, std::span<uint8_t> out) {
        if (off + out.size() > partition + img.size()) return false;
        for (size_t k = 0; k < out.size(); ++k) out[k] = off + k < partition ? uint8_t(0) : img[size_t(off + k - partition)];
        return true;
    };
}

// The image with `xbe` as its default.xbe (from sector 40) and `folders`
// (directories) beside it, a chain to the right in the root's tree.
std::vector<uint8_t> make_disc_with(const std::vector<uint8_t>& xbe, const std::vector<std::string>& folders) {
    auto img = make_disc();
    img.resize(40 * 2048 + (xbe.size() + 2047) / 2048 * 2048, 0);
    std::vector<std::pair<uint32_t, DiscEntry>> root;
    for (size_t k = 0; k <= folders.size(); ++k) {
        const uint32_t off = uint32_t(k) * 32;
        const uint16_t next = k == folders.size() ? 0 : uint16_t((off + 32) / 4);
        if (k == 0) root.push_back({off, {"default.xbe", 0, next, 40, uint32_t(xbe.size()), 0x20}});
        else root.push_back({off, {folders[k - 1], 0, next, 34, 2048, 0x10}});
    }
    put_dir(img, 0, 33, root);
    std::memcpy(&img[40 * 2048], xbe.data(), xbe.size());
    return img;
}

#include "input_cases.inc"

// The MMX lane helpers the lifter emits (rt::mmx), against values worked by hand.
void test_mmx() {
    using namespace qilin::rt::mmx;
    const uint64_t a = 0x7F80FF0001FE8000ull, b = 0x7F7F01000180FF7Full;
    CHECK(cmpeq<uint8_t>(a, b) == 0xFF0000FFFF000000ull);
    CHECK(cmpeq<uint16_t>(a, b) == 0);
    CHECK(cmpgt<int8_t>(a, b) == 0x0000000000FF0000ull);  // signed: only 0xFE (-2) > 0x80 (-128)
    CHECK(cmpgt<int16_t>(0x0001FFFF80007FFFull, 0x00008000FFFF7FFEull) == 0xFFFFFFFF0000FFFFull);
    CHECK(avg<uint8_t>(0x00FF0102ull, 0x00FF0203ull) == 0x00FF0203ull);  // (x + y + 1) >> 1
    CHECK(avg<uint16_t>(0xFFFFull, 0xFFFEull) == 0xFFFFull);
    CHECK(min<uint8_t>(0x80017F00ull, 0x7F028001ull) == 0x7F017F00ull);
    CHECK(max<int16_t>(0x8000000100000000ull, 0x7FFFFFFF0000FFFFull) == 0x7FFF000100000000ull);
    CHECK(addsat<uint8_t>(0xF0010000ull, 0x20020000ull) == 0xFF030000ull);
    CHECK(addsat<int8_t>(0x7F80ull, 0x01FFull) == 0x7F80ull);
    CHECK(subsat<uint8_t>(0x10200000ull, 0x20100000ull) == 0x00100000ull);
    CHECK(subsat<int8_t>(0x807Full, 0x01FFull) == 0x807Full);
    CHECK(pmulhuw(0xFFFF0002ull, 0xFFFF8000ull) == 0xFFFE0001ull);
}

void test_xiso() {
    for (uint64_t partition : {uint64_t(0), uint64_t(0x18300000)}) {
        const std::vector<uint8_t> img = make_disc();
        auto iso = Xiso::open(reader(img, partition), partition + img.size());
        CHECK(iso.has_value());
        if (!iso) continue;
        CHECK(iso->partition_offset() == partition);
        auto& fs = iso->files();
        // Name order within a directory, a directory before its contents.
        CHECK(fs.size() == 4 && fs[0].path == "audio" && fs[0].directory && fs[1].path == "audio/Track01.wma" &&
              fs[2].path == "default.xbe" && fs[3].path == "media.dat" && fs[3].size == 0);
        const XisoFile* xbe = iso->find("DEFAULT.XBE");
        CHECK(xbe && xbe->size == 5 && xbe->offset == partition + 36 * 2048);
        if (xbe) {
            auto data = iso->read(*xbe);
            CHECK(data && data->size() == 5 && std::memcmp(data->data(), "XBEH!", 5) == 0);
        }
        const XisoFile* wma = iso->find("audio/track01.wma");
        CHECK(wma && iso->read(*wma) && iso->read(*wma)->size() == 3);
        CHECK(iso->find("nothing") == nullptr);
        CHECK(!iso->read(fs[0]));  // a directory is not a file
    }
    std::vector<uint8_t> img = make_disc();
    const std::vector<uint8_t> good = img;
    // Not a disc image at all.
    {
        std::vector<uint8_t> junk(40 * 2048, 0x5A);
        CHECK(!Xiso::open(reader(junk), junk.size()));
        std::vector<uint8_t> tiny(100, 0);
        CHECK(!Xiso::open(reader(tiny), tiny.size()));
    }
    // The closing signature missing.
    img[32 * 2048 + 2047] ^= 1;
    CHECK(!Xiso::open(reader(img), img.size()));
    img = good;
    // A damaged probe at the standalone offset must not mask a full-disc partition.
    {
        constexpr uint64_t full_partition = 0x18300000;
        const auto damaged = img;
        const auto full = reader(good, full_partition);
        auto probe = [&](uint64_t offset, std::span<uint8_t> output) {
            if (offset == 32 * 2048) {
                std::memcpy(output.data(), damaged.data() + offset, output.size());
                output.back() ^= 1;
                return true;
            }
            return full(offset, output);
        };
        const auto parsed = Xiso::open(probe, full_partition + good.size());
        CHECK(parsed && parsed->partition_offset() == full_partition);
        const auto unreadable = Xiso::open([&](uint64_t offset, std::span<uint8_t> output) {
            return offset != 32 * 2048 && full(offset, output);
        }, full_partition + good.size());
        CHECK(unreadable && unreadable->partition_offset() == full_partition);
    }
    {
        put32(img, 32 * 2048 + 24, 13);
        const auto truncated = Xiso::open(reader(img), img.size());
        CHECK(!truncated && truncated.error().contains("truncated directory"));
        img = good;
        put32(img, 33 * 2048 + 64 + 4, UINT32_MAX);
        const auto parsed = Xiso::open(reader(img), img.size());
        CHECK(parsed.has_value());
        if (parsed) {
            const auto* empty = parsed->find("media.dat");
            CHECK(empty != nullptr);
            if (empty) {
                const auto data = parsed->read(*empty);
                CHECK(data && data->empty());
                std::ostringstream output;
                CHECK(parsed->copy(*empty, output, {}));
                CHECK(output.str().empty());
            }
        }
        img = good;
    }

    // A file running past the image's end.
    {
        const uint32_t too_big = 0x7FFFFFFF;
        std::memcpy(&img[33 * 2048 + 8], &too_big, 4);
        auto r = Xiso::open(reader(img), img.size());
        CHECK(!r && r.error().contains("default.xbe"));
        img = good;
    }
    // A tree that loops: the right child of "media.dat" is an entry already walked.
    {
        img[33 * 2048 + 64 + 2] = 8;  // offset 32: "audio", already walked
        auto r = Xiso::open(reader(img), img.size());
        CHECK(!r && r.error().contains("loops"));
        img = good;
    }
    // An entry offset past the table, and a name running past it.
    {
        img[33 * 2048 + 2] = 0xF0, img[33 * 2048 + 3] = 0x01;  // right child at 0x7C0: inside the table, but its name runs past the end
        auto r = Xiso::open(reader(img), img.size());
        CHECK(!r);
        img = good;
        img[33 * 2048 + 2] = 0xFE, img[33 * 2048 + 3] = 0x7F;  // right child far outside the table
        CHECK(!Xiso::open(reader(img), img.size()));
        img = good;
    }
    // A directory table outside the image.
    {
        const uint32_t distant = 5000;
        std::memcpy(&img[33 * 2048 + 32 + 4], &distant, 4);
        auto r = Xiso::open(reader(img), img.size());
        CHECK(!r && r.error().contains("audio"));
        img = good;
    }
    // A name that would leave the folder it is extracted to.
    {
        std::memcpy(&img[33 * 2048 + 64 + 14], "../a.dat ", 9);
        CHECK(!Xiso::open(reader(img), img.size()));
    }
}

// load_game_executable (game_file.hpp), which qilin_run and every qilin
// command start from: the three forms a player's copy comes in, and the
// messages for the ways a path can be wrong.
void test_game_file() {
    namespace fs = std::filesystem;
    const fs::path dir = qilin::test::temp_place(fs::path(u8"ghoulies-game-file-保存"));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "disc", ec);
    fs::create_directories(dir / "empty", ec);
    CHECK(!ec);
    const auto put = [](const fs::path& path, std::span<const uint8_t> bytes) {
        std::ofstream output(path, std::ios::binary);
        output.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    };
    const std::vector<uint8_t> xbe = make_xbe();
    put(dir / "disc" / "DEFAULT.XBE", xbe);  // as some extractors name it
    put(dir / "game.iso", make_disc());
    put(dir / "zero.xbe", {});
    const auto load = [](const fs::path& path) { return load_game_executable(utf8_path(path)); };

    // An extracted disc's folder, default.xbe itself and a disc image.
    auto bytes = load(dir / "disc");
    CHECK(bytes && *bytes == xbe);
    bytes = load(dir / "disc" / "DEFAULT.XBE");
    CHECK(bytes && *bytes == xbe);
    bytes = load(dir / "game.iso");
    CHECK(bytes && bytes->size() == 5 && std::memcmp(bytes->data(), "XBEH!", 5) == 0);
    CHECK(is_disc_image(utf8_path(dir / "game.iso")) && !is_disc_image(utf8_path(dir / "disc" / "DEFAULT.XBE")));

    // What a player is told: a path that isn't there, a folder without the
    // game, an empty file.
    bytes = load(dir / "missing");
    CHECK(!bytes && bytes.error().ends_with("doesn't exist"));
    bytes = load(dir / "empty");
    CHECK(!bytes && bytes.error().contains("holds no default.xbe") && bytes.error().contains("extracted"));
    // A folder holding the disc image, not yet extracted: the image named.
    bytes = load(dir);
    CHECK(!bytes && bytes.error().contains("holds no default.xbe, but the disc image game.iso: extract it"));
    bytes = load(dir / "zero.xbe");
    CHECK(!bytes && bytes.error().contains("empty executable"));

    // An image split into files: whole by its first part, wherever it was cut
    // (in the middle of a file on the disc here); a part missing, and a later
    // part chosen, are said.
    const std::vector<uint8_t> image = make_disc();
    const size_t cut = 36 * 2048 + 2, second = 37 * 2048 + 1;
    fs::create_directories(dir / "split", ec);
    put(dir / "split" / "game.1.iso", std::span(image).first(cut));
    auto split = Xiso::open(utf8_path(dir / "split" / "game.1.iso"));
    CHECK(!split && split.error().contains("game.2.iso isn't beside this one"));
    put(dir / "split" / "game.2.iso", std::span(image).subspan(cut, second - cut));
    put(dir / "split" / "game.3.iso", std::span(image).subspan(second));
    bytes = load(dir / "split" / "game.1.iso");
    CHECK(bytes && bytes->size() == 5 && std::memcmp(bytes->data(), "XBEH!", 5) == 0);
    split = Xiso::open(utf8_path(dir / "split" / "game.1.iso"));
    const XisoFile* across = split ? split->find("audio/track01.wma") : nullptr;
    CHECK(across && split->read(*across) == std::vector<uint8_t>({'w', 'm', 'a'}));
    split = Xiso::open(utf8_path(dir / "split" / "game.3.iso"));
    CHECK(!split && split.error().contains("part 3 of a disc image") && split.error().ends_with("game.1.iso"));

    // What else gets taken for a disc image, by its first bytes.
    const auto kind = [&](std::string_view head, size_t size) {
        std::vector<uint8_t> file(size, 0);
        std::copy(head.begin(), head.end(), file.begin());
        put(dir / "other.iso", file);
        return Xiso::other_kind(dir / "other.iso");
    };
    CHECK(kind("PK\x03\x04", 64).starts_with("a zip archive") && kind("CISO", 64).contains("(CSO)") && kind("", 0).starts_with("an empty file"));
    CHECK(kind("anything", 64).empty() && kind("PK", 2).empty() && kind("", 20 * 2048).empty() && Xiso::other_kind(dir / "game.iso").empty());
    std::vector<uint8_t> video(20 * 2048, 0);
    std::memcpy(&video[16 * 2048], "\x01" "CD001", 6);
    put(dir / "other.iso", video);
    split = Xiso::open(utf8_path(dir / "other.iso"));
    CHECK(!split && split.error().starts_with("not an Xbox disc image but an ordinary CD or DVD image"));

    // An extraction clears away what one that was stopped long ago left
    // beside the files, and leaves alone what may still be running.
    split = Xiso::open(utf8_path(dir / "game.iso"));
    const fs::path out = dir / "out", old_stage = out / ".qilin-extract-0", new_stage = out / ".qilin-extract-1";
    fs::create_directories(old_stage, ec);
    fs::create_directories(new_stage, ec);
    put(old_stage / "payload", xbe);
    put(new_stage / "payload", xbe);
    fs::last_write_time(old_stage / "payload", fs::file_time_type::clock::now() - std::chrono::hours(2), ec);
    CHECK(!ec && split && extract_xiso(*split, dir / "game.iso", out, "").has_value());
    CHECK(!fs::exists(old_stage) && fs::exists(new_stage / "payload") && fs::file_size(out / "default.xbe", ec) == 5);
    fs::remove_all(dir, ec);
}

// The helpers that take the host's own instruction where it has the x86's
// rule (guest.hpp: cvt*, fist*, sqrt, the 32-bit divide, overlapping movs)
// against that rule written out, over the values where they could part.
void test_host_instructions() {
    const double inf = std::numeric_limits<double>::infinity();
    std::vector<double> values = {0.0, 0.5, 1.0, 1.5, 2.5, 3.5, 0.49999999999999994, 1e-310, 32766.5, 32767.0, 32767.5, 32768.0, 32768.5, 32769.0,
                                  2147483646.5, 2147483647.0, 2147483647.5, 2147483648.0, 2147483648.5, 2147483649.0, 4294967296.0,
                                  4503599627370497.5, 9223372036854774784.0, 9223372036854775808.0, 9223372036854777856.0, 1e300,
                                  0x1.fffffep127, 0x1.ffffffp127, 0x1p-149, 0x1p-150, 0x1.8p-149, 0x1.000001p0, 0x1.000003p0, inf,
                                  std::bit_cast<double>(0x7FF8000000000000ull), std::bit_cast<double>(0x7FF0000000000001ull)};
    for (size_t k = values.size(); k-- > 0;) values.push_back(rt::dfrom(rt::dbits(values[k]) ^ 0x8000000000000000ull));
    bool ints = true, singles = true, floats = true, roots = true;
    for (const double v : values) {
        for (const uint32_t mode : {0u, 1u, 2u, 3u}) {
            const uint32_t cw = 0x007Fu | (mode << 10);
            const double r = mode == 0 ? std::nearbyint(v) : mode == 1 ? std::floor(v) : mode == 2 ? std::ceil(v) : std::trunc(v);
            const uint16_t w16 = r >= -32768.0 && r <= 32767.0 ? uint16_t(int16_t(r)) : uint16_t(0x8000u);
            const uint32_t w32 = r >= -2147483648.0 && r <= 2147483647.0 ? uint32_t(int32_t(r)) : 0x80000000u;
            const uint64_t w64 = r >= -0x1p63 && r < 0x1p63 ? uint64_t(int64_t(r)) : 0x8000000000000000ull;
            ints = ints && rt::fist16(cw, v) == w16 && rt::fist32(cw, v) == w32 && rt::fist64(cw, v) == w64;
            if (v != v || std::isinf(v)) continue;
            // A directed store is the nearest one, a step back if that went past v.
            const float near = float(v);
            const bool up = mode == 2 || (mode == 3 && v < 0), down = mode == 1 || (mode == 3 && v > 0);
            float want = near;
            if (down && double(near) > v) want = std::nextafter(near, -std::numeric_limits<float>::infinity());
            if (up && double(near) < v) want = std::nextafter(near, std::numeric_limits<float>::infinity());
            singles = singles && rt::fst32(cw, v) == rt::u32(want);
        }
        const float s = rt::f32(rt::fst32(v));
        const float t = std::trunc(s), n = std::nearbyint(s);
        floats = floats && rt::cvtt_f32_i32(s) == (t >= -0x1p31f && t < 0x1p31f ? uint32_t(int32_t(t)) : 0x80000000u) &&
                 rt::cvt_f32_i32(s) == (n >= -0x1p31f && n < 0x1p31f ? uint32_t(int32_t(n)) : 0x80000000u);
        if (s >= 0.0f) roots = roots && rt::sqrtss(rt::u32(s)) == rt::u32(std::sqrt(s));
    }
    CHECK(ints);
    CHECK(singles);
    CHECK(floats);
    CHECK(roots && rt::sqrtss(0x80000000u) == 0x80000000u && rt::sqrtss(0xBF800000u) == 0xFFC00000u &&
          rt::sqrtss(0xFFA00005u) == 0xFFE00005u);  // -0; an invalid operation; a NaN made quiet

    // div and idiv r/m32: quotient, remainder or trap as the 64-bit sum gives them.
    const uint32_t parts[] = {0, 1, 2, 3, 7, 10, 0x7FFFFFFEu, 0x7FFFFFFFu, 0x80000000u, 0x80000001u, 0xFFFFFFF9u, 0xFFFFFFFEu, 0xFFFFFFFFu};
    bool same = true;
    for (const uint32_t hi : parts)
        for (const uint32_t lo : parts)
            for (const uint32_t dv : parts)
                for (const bool is_signed : {false, true}) {
                    const uint64_t n = (uint64_t(hi) << 32) | lo;
                    std::string want;
                    uint32_t q = lo, r = hi;  // a trap leaves both
                    if (dv == 0) want = "divide by zero (#DE)";
                    else if (!is_signed) {
                        if (n / dv > UINT32_MAX) want = "divide overflow (#DE)";
                        else q = uint32_t(n / dv), r = uint32_t(n % dv);
                    } else if (n == 0x8000000000000000ull && dv == 0xFFFFFFFFu) want = "divide overflow (#DE)";
                    else {
                        const int64_t sn = int64_t(n), sd = int32_t(dv), sq = sn / sd;
                        if (sq != int32_t(sq)) want = "divide overflow (#DE)";
                        else q = uint32_t(sq), r = uint32_t(sn % sd);
                    }
                    uint32_t eax = lo, edx = hi;
                    std::string got;
                    try {
                        if (is_signed) rt::idiv32(eax, edx, dv, 0);
                        else rt::div32(eax, edx, dv, 0);
                    } catch (const std::runtime_error& e) {
                        got = e.what();
                    }
                    same = same && got == want && eax == q && edx == r;
                }
    CHECK(same);

    // rep movs over itself, each distance and size, both directions: as one
    // element read whole and then written, over and over.
    bool copies = true;
    for (const uint32_t size : {1u, 2u, 4u})
        for (uint32_t from = 20; from <= 40; ++from)
            for (const bool back : {false, true}) {
                std::vector<uint8_t> got(96), want(96);
                for (size_t k = 0; k < got.size(); ++k) got[k] = want[k] = uint8_t(k * 7 + 1);
                uint32_t esi = from, edi = 30, ecx = 5;
                for (uint32_t k = 0; k < ecx; ++k) {
                    uint8_t element[4];
                    const uint32_t at = back ? 0u - k * size : k * size;
                    std::memcpy(element, &want[esi + at], size);
                    std::memcpy(&want[edi + at], element, size);
                }
                const rt::Mem m{got.data(), got.size()};
                if (back) rt::rep_movs_back(m, esi, edi, ecx, size, 0);
                else rt::rep_movs(m, esi, edi, ecx, size, 0);
                const uint32_t moved = back ? 0u - 5 * size : 5 * size;
                copies = copies && got == want && esi == from + moved && edi == 30 + moved && ecx == 0;
            }
    CHECK(copies);
}

// The conditions the lifter reads straight from a floating-point compare
// (plan_fusion), and the cases it must leave to the flags.
void test_float_conditions() {
    auto lift = [](std::initializer_list<uint8_t> code, std::initializer_list<uint32_t> insns) {
        auto bytes = make_xbe();
        std::copy(code.begin(), code.end(), bytes.begin() + 0x1000);
        auto image = Xbe::parse(bytes);
        if (!image) return std::string();
        Decoder decoder(*image);
        Function fn;
        fn.start = 0x11000;
        fn.insns.assign(insns.begin(), insns.end());
        return Lifter(decoder).lift(fn).value_or(std::string());
    };
    // ucomiss xmm0, xmm1; lahf; test ah, 0x44; jp: float equality.
    std::string r = lift({0x0F, 0x2E, 0xC1, 0x9F, 0xF6, 0xC4, 0x44, 0x7A, 0x01, 0xC3, 0xC3},
                         {0x11000, 0x11003, 0x11004, 0x11007, 0x11009, 0x1100A});
    CHECK(r.contains("k_feq = a == b;") && r.contains("pf = !k_feq;") && !r.contains("parity8"));
    // The same with a second way to the test (a jz over the lahf): ah may be anything, so the parity is taken.
    r = lift({0x85, 0xC9, 0x74, 0x04, 0x0F, 0x2E, 0xC1, 0x9F, 0xF6, 0xC4, 0x44, 0x7A, 0x01, 0xC3, 0xC3},
             {0x11000, 0x11002, 0x11004, 0x11007, 0x11008, 0x1100B, 0x1100D, 0x1100E});
    CHECK(!r.empty() && !r.contains("k_feq") && r.contains("parity8"));
    // Another mask (CF and ZF: 0x41) isn't the equality test.
    r = lift({0x0F, 0x2E, 0xC1, 0x9F, 0xF6, 0xC4, 0x41, 0x7A, 0x01, 0xC3, 0xC3},
             {0x11000, 0x11003, 0x11004, 0x11007, 0x11009, 0x1100A});
    CHECK(!r.empty() && !r.contains("k_feq") && r.contains("parity8"));
    // comiss xmm0, xmm1; jbe and ja: a NaN counts as below.
    r = lift({0x0F, 0x2F, 0xC1, 0x76, 0x01, 0xC3, 0xC3}, {0x11000, 0x11003, 0x11005, 0x11006});
    CHECK(r.contains("k_be = !(a > b);") && r.contains("if (k_be)"));
    r = lift({0x0F, 0x2F, 0xC1, 0x77, 0x01, 0xC3, 0xC3}, {0x11000, 0x11003, 0x11005, 0x11006});
    CHECK(r.contains("k_nbe = a > b;") && r.contains("if (k_nbe)"));
    // jb reads the carry alone: set by a NaN too.
    r = lift({0x0F, 0x2F, 0xC1, 0x72, 0x01, 0xC3, 0xC3}, {0x11000, 0x11003, 0x11005, 0x11006});
    CHECK(r.contains("cf = !(a >= b);"));
    // cdq; idiv ecx, and div.
    r = lift({0x99, 0xF7, 0xF9, 0x33, 0xD2, 0xF7, 0xF1, 0xC3}, {0x11000, 0x11001, 0x11003, 0x11005, 0x11007});
    CHECK(r.contains("rt::idiv32(eax, edx, ecx, 0x11001u);") && r.contains("rt::div32(eax, edx, ecx, 0x11005u);"));
}

}  // namespace

// The runtime's fail-loudly hook: tests turn traps into exceptions.
namespace qilin::rt {
void trap(uint32_t, const char* why) { throw std::runtime_error(why); }
}  // namespace qilin::rt

int main(int argc, char** argv) {
    // `qilin_tests --write-xbe <file>`: the synthetic XBE as a file, for the
    // tests that run the qilin tool itself (CMakeLists.txt); `--write-disc
    // <file>`, a disc image holding it and the game's three folders.
    if (argc == 3 && (std::string_view(argv[1]) == "--write-xbe" || std::string_view(argv[1]) == "--write-disc")) {
        const std::vector<uint8_t> d =
            std::string_view(argv[1]) == "--write-xbe" ? make_xbe() : make_disc_with(make_xbe(), {"bundles", "demand", "xwavebank"});
        std::FILE* f = std::fopen(argv[2], "wb");
        if (!f || std::fwrite(d.data(), 1, d.size(), f) != d.size() || std::fclose(f) != 0) {
            std::println(stderr, "cannot write {}", argv[2]);
            return 1;
        }
        return 0;
    }
    {
        const auto path = qilin::test::temp_place(std::filesystem::path(u8"ghoulies-é-保存.xbe"));
        const auto bytes = make_xbe();
        { std::ofstream output(path, std::ios::binary); output.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size())); }
        CHECK(Xbe::load(utf8_path(path)).has_value());
        std::filesystem::remove(path);
    }

    // ---------------------------------------------------------------- loader
    auto loaded = Xbe::parse(make_xbe());
    CHECK(loaded.has_value());
    if (!loaded) {
        std::println(stderr, "parse failed: {}", loaded.error());
        return 1;
    }
    const Xbe& x = *loaded;
    CHECK(x.kind == "retail");
    CHECK(x.entry == 0x11000);
    CHECK(x.kthunk == 0x12000);
    CHECK(x.kernel_imports == std::vector<uint32_t>{1});
    CHECK(x.cert.title_name == "T\xF0\x9F\x98\x80");  // surrogate pair -> 4-byte UTF-8
    CHECK(x.sections.size() == 2 && x.sections[0].code && !x.sections[1].code);
    CHECK(x.code_section_at(0x11000) == &x.sections[0]);
    CHECK(x.code_section_at(0x113FF) == &x.sections[0]);
    CHECK(x.code_section_at(0x11400) == nullptr);
    CHECK(x.code_section_at(0x12000) == nullptr);  // .rdata is not code

    // ------------------------------------------------- other builds (shape.hpp)
    {
        // The build description: by hash, then by certificate.
        const auto& usa = game::kBuilds[0];
        CHECK(usa.pinned() && usa.sha256 == game::kSha256);
        auto pick = game::select_build(usa.sha256, 0, 0, 0);
        CHECK(pick.build == &usa && pick.match == game::BuildMatch::Pinned);
        pick = game::select_build("0", usa.title_id, 1, usa.timestamp);  // the USA's certificate, another hash
        CHECK(pick.build == &usa && pick.match == game::BuildMatch::Unchecked);
        const auto& pal = game::kBuilds[1];
        CHECK(pal.pinned() && pal.sha256 != usa.sha256 && pal.regions == 4);
        pick = game::select_build(pal.sha256, pal.title_id, pal.regions, pal.timestamp);
        CHECK(pick.build == &pal && pick.match == game::BuildMatch::Pinned);
        pick = game::select_build("0", pal.title_id, pal.regions, pal.timestamp);
        CHECK(pick.build == &pal && pick.match == game::BuildMatch::Unchecked);
        CHECK(game::select_build("0", pal.title_id, pal.regions, 12345).match == game::BuildMatch::None);
        const auto& japan = game::kBuilds[2];
        CHECK(japan.pinned() && !japan.reference_layout);
        pick = game::select_build(japan.sha256, japan.title_id, japan.regions, japan.timestamp);
        CHECK(pick.build == &japan && pick.match == game::BuildMatch::Pinned);
        pick = game::select_build("0", japan.title_id, japan.regions, japan.timestamp);
        CHECK(pick.build == &japan && pick.match == game::BuildMatch::Unchecked);
        pick = game::select_build("0", usa.title_id, 1, 12345);  // a USA certificate of another build
        CHECK(pick.match == game::BuildMatch::None);
        CHECK(game::select_build("0", 0x12345678u, 7, 0).match == game::BuildMatch::None);

        // Patterns: parsed, found only where they match, "??" any byte.
        CHECK(!BytePattern::parse("8B4").has_value() && !BytePattern::parse("8BZZ").has_value());
        const auto p = BytePattern::parse("??????");
        CHECK(p && p->bytes.size() == 3 && !p->fixed[0]);
        const auto led = BytePattern::parse("90|C3");  // the address after the bytes leading up to it
        CHECK(led && led->offset == 1 && led->bytes.size() == 2 && !BytePattern::parse("9|0C3").has_value());
        // Written back as read, a "|" after every byte included.
        for (const char* text : {"90|C3", "8B??|C3", "90C3|", "??90"}) {
            const auto read = BytePattern::parse(text);
            CHECK(read && pattern_text(*read) == text);
        }
        const std::vector<uint32_t> found = find_pattern(x, *BytePattern::parse(std::format("{:02X}", x.u8(0x11000))), 1);
        CHECK(found.size() == 1 && found[0] >= 0x11000 && found[0] < 0x11400);
        const std::vector<uint32_t> none = find_pattern(x, *BytePattern::parse("0102030405060708090A0B0C0D0E0F"));
        CHECK(none.empty());

        // Every address game.hpp records as code has its anchor, once.
        std::vector<uint32_t> anchored;
        for (const Anchor& a : game::kAnchors) {
            CHECK(a.symbol.empty() != a.pattern.empty());
            if (!a.pattern.empty()) CHECK(BytePattern::parse(a.pattern).has_value());
            anchored.push_back(a.pinned);
        }
        std::ranges::sort(anchored);
        CHECK(anchored == game::anchored_addresses());

        // The scan runs on any XBE (the synthetic one has no XDK libraries).
        CHECK(scan_xdk_symbols(make_xbe()).empty());
    }

    {
        auto bad = make_xbe();
        bad[0] = 'Y';
        auto r = Xbe::parse(bad);
        CHECK(!r && r.error().contains("bad magic"));
        auto truncated = make_xbe();
        truncated.resize(0x200);
        CHECK(!Xbe::parse(truncated).has_value());
        // A kernel thunk table with no terminating zero before its section's
        // file bytes end is refused here, before XbSymbolDatabase (which
        // reads it up to a zero, unbounded) is given the file.
        auto unterminated = make_xbe();
        for (size_t at = 0x1400; at < 0x1600; at += 4) put32(unterminated, at, 0x80000001);
        const auto thunks = Xbe::parse(unterminated);
        CHECK(!thunks && thunks.error().contains("kernel thunk table"));
    }

    {
        // An exclusive end at 4 GiB cannot fit the loader's uint32_t ranges.
        // Keep raw size zero here so the old loader's bug is an acceptance
        // failure rather than an out-of-bounds write in this regression test.
        auto malformed = make_xbe();
        put32(malformed, 0x11C, 3);
        const size_t section = 0x200 + 2 * 56;
        put32(malformed, section + 4, 0xFFFFE000);
        put32(malformed, section + 8, 0x2000);
        put32(malformed, section + 20, kBase + 0x308);
        const auto result = Xbe::parse(malformed);
        CHECK(!result && result.error().contains("address space"));
        // File-backed data must be refused before any image copy is attempted.
        put32(malformed, section + 16, 1);
        CHECK(!Xbe::parse(malformed));
        put32(malformed, section + 8, 0x2001);
        CHECK(!Xbe::parse(malformed));
        malformed = make_xbe();
        put32(malformed, 0x104, 0xFFFFF000);
        const auto headers = Xbe::parse(malformed);
        CHECK(!headers && headers.error().contains("headers wrap"));
    }

    {
        auto image = make_xbe();
        put32(image, 0x104, 0xFFFFD000);
        const auto wrapping_size = Xbe::parse(image);
        CHECK(!wrapping_size && wrapping_size.error().contains("declared image wraps"));
        image = make_xbe();
        put32(image, 0x200 + 16, 0x100);
        put32(image, 0x128, 0x11100 ^ 0xA8FC57AB);
        const auto bss_entry = Xbe::parse(image);
        CHECK(!bss_entry && bss_entry.error().contains("entry point"));
        image = make_xbe();
        put32(image, 0x200 + 56, 6);
        put32(image, 0x128, 0x12000 ^ 0xA8FC57AB);
        const auto noncode_entry = Xbe::parse(image);
        CHECK(!noncode_entry && noncode_entry.error().contains("entry point"));
        image = make_xbe();
        put32(image, 0x158, 0x11400 ^ 0x5B6D40B6);
        const auto gap = Xbe::parse(image);
        CHECK(!gap && gap.error().contains("file-backed"));
        image = make_xbe();
        put32(image, 0x200 + 56 + 16, 4);
        const auto missing_terminator = Xbe::parse(image);
        CHECK(!missing_terminator && missing_terminator.error().contains("file-backed"));
        image = make_xbe();
        put32(image, 0x158, 0x12001 ^ 0x5B6D40B6);
        const auto unaligned = Xbe::parse(image);
        CHECK(!unaligned && unaligned.error().contains("misaligned"));
        image = make_xbe();
        put32(image, 0x1400, 0x80000000);
        const auto ordinal_zero = Xbe::parse(image);
        CHECK(!ordinal_zero && ordinal_zero.error().contains("ordinal zero"));
    }

    // ---------------------------------------------------------------- decoder
    Decoder dec(x);
    const Insn* call = dec.decode(0x11000);
    CHECK(call && call->is_call() && call->len == 5 && call->rel_target() == 0x11010u);
    CHECK(dec.decode(0x11000) == call);  // cached
    const Insn* jmp = dec.decode(0x11019);
    CHECK(jmp && jmp->is_jmp() && jmp->op[0].kind == Operand::Kind::Mem && jmp->op[0].scale == 4);
    CHECK(dec.decode(0x11017)->is_cond_branch());
    CHECK(dec.bytes(*call).size() == 5 && dec.bytes(*call)[0] == 0xE8);
    CHECK(dec.format(*jmp).contains("jmp"));
    CHECK(dec.decode(0x11000)->implausible_reason() == nullptr);

    // ---------------------------------------------------------------- CFG
    // The settings a build's analysis would give (game.hpp): pointers into
    // .text, 16-byte function alignment there, one lifted region.
    CfgConfig cc;
    cc.dataptr_lo = 0x11000;
    cc.dataptr_hi = 0x11400;
    cc.aligned_regions = {{0x11000, 0x11400}};
    cc.text_regions = {{"game", 0x11000, 0x11400, true}};
    Cfg cfg(x, dec, cc);
    cfg.run();
    auto& f = cfg.functions();
    CHECK(f.contains(0x11000) && f.contains(0x11010) && f.contains(0x11100) && f.contains(0x11130));
    CHECK(f.contains(0x112A0));  // after int3 padding, and pointed to from .rdata
    CHECK(!f.contains(0x112B0));  // loop head behind alignment filler is a label
    if (f.contains(0x112A0)) CHECK(std::ranges::binary_search(f.at(0x112A0).insns, 0x112B0u));
    CHECK(f.contains(0x112D0) && f.at(0x112D0).origin == Origin::Eh);  // __ehhandler stub
    CHECK(f.contains(0x112E0));  // unwind funclet
    CHECK(f.size() == 14);  // nothing seeded inside the jump/index tables or the filler
    if (f.contains(0x11300) && f.at(0x11300).jtabs.size() == 1) {
        auto& t = f.at(0x11300).jtabs[0];  // proven by value ranges, not by a cmp next to the jump
        CHECK(t.how == "range" && t.bounded && t.first == 0);
        CHECK((t.entries == std::vector<uint32_t>{0x11316, 0x11318, 0x1131A, 0x1131C}));
    } else CHECK(false);
    if (f.contains(0x11340) && f.at(0x11340).jtabs.size() == 1) {
        auto& t = f.at(0x11340).jtabs[0];
        CHECK(t.how == "range" && t.bounded && t.first == -4);
        CHECK((t.entries == std::vector<uint32_t>{0x11353, 0x11356, 0x11359, 0x1135C}));
        CHECK(t.data_lo() == 0x11330u && t.data_hi() == 0x11340u);
    } else CHECK(false);
    {
        const Insn* fc = dec.decode(0x112E0);  // fcomip: ZF, PF, CF set; OF, SF, AF cleared
        CHECK(fc && fc->flags_written == 63 && fc->flags_defined == 63 && fc->flags_read == 0);
    }
    {
        // Every byte of the synthetic code section accounted for. (It lies
        // outside the game's text regions, so it comes back as one region
        // that isn't marked lifted; counting only lifted regions, as this
        // did, counted nothing.)
        // The one span left is 113EB-113F1, the two functions off the
        // 16-byte grid that the lifter test below describes by hand, which
        // nothing calls.
        auto cov = cfg.coverage();
        uint64_t unknown = 0, code = 0;
        std::vector<std::pair<uint32_t, uint32_t>> spans;
        for (auto& r : cov) {
            unknown += r.unknown, code += r.code;
            for (auto& g : r.unknown_spans) spans.emplace_back(g.addr, uint32_t(g.size));
        }
        CHECK(!cov.empty() && code > 0);
        CHECK(unknown == 7 && (spans == std::vector<std::pair<uint32_t, uint32_t>>{{0x113EBu, 7u}}));
    }
    for (const uint8_t jump : {uint8_t(0x73), uint8_t(0x75)}) {
        // 11010's switch with `jae` behind its `cmp eax, 2` has two entries,
        // not three; with `jne`, which bounds nothing, the compare isn't believed.
        auto bytes = make_xbe();
        bytes[0x1017] = jump;
        auto other = Xbe::parse(bytes);
        CHECK(other.has_value());
        if (!other) continue;
        Decoder d(*other);
        Cfg switches(*other, d, cc);
        switches.run();
        const auto& g = switches.functions();
        CHECK(g.contains(0x11010) && g.at(0x11010).jtabs.size() == 1);
        if (!g.contains(0x11010) || g.at(0x11010).jtabs.empty()) continue;
        const JumpTable& t = g.at(0x11010).jtabs[0];
        if (jump == 0x73) CHECK(t.how == "cmp" && t.bounded && t.entries == (std::vector<uint32_t>{0x11020, 0x11023}));
        else CHECK(t.how != "cmp");
    }
    {
        // Declared entries (game.hpp's start-up roots and lifted library
        // functions): a function right after another's ret, with no padding
        // and no pointer to it outside its code section (Direct3D's complex
        // render-state setters, reached only through a table in D3D's own
        // code), is found only when declared; a declared address that is a
        // label of another function doesn't split that function.
        auto bytes = make_xbe();
        const uint8_t after_ret[] = {0xB8, 0x07, 0x00, 0x00, 0x00, 0xC3};  // 11132 mov eax, 7; ret
        std::memcpy(&bytes[0x1132], after_ret, sizeof after_ret);
        put32(bytes, 0x1138, 0x11132);  // the table holding it, in .text
        auto x3 = Xbe::parse(bytes);
        CHECK(x3.has_value());
        if (x3) {
            Decoder d3(*x3);
            Cfg plain(*x3, d3, cc);
            plain.run();
            CHECK(!plain.functions().contains(0x11132));
            CfgConfig declared = cc;
            declared.entries = {0x11132, 0x112B0};
            Cfg withd(*x3, d3, declared);
            withd.run();
            const auto& g = withd.functions();
            CHECK(g.contains(0x11132) && g.at(0x11132).insns == (std::vector<uint32_t>{0x11132, 0x11137}));
            CHECK(!g.contains(0x112B0));
            if (g.contains(0x112A0)) CHECK(std::ranges::binary_search(g.at(0x112A0).insns, 0x112B0u));
            else CHECK(false);
            CHECK(g.size() == plain.functions().size() + 1);
        }
    }
    {
        // A declared entry right after a jump table that a weak seed (the
        // table follows padding) decoded on through: it is owned when the
        // declared ones are seeded, and is code again once that seed is
        // dropped as data.
        auto bytes = make_xbe();
        std::memset(&bytes[0x102A], 0xCC, 0x16);  // up to 11010's table at 11040
        const uint8_t setter[] = {
            0x8B, 0x44, 0x24, 0x04,              // 1104C mov eax, [esp+4]
            0x8B, 0x0D, 0x00, 0x20, 0x01, 0x00,  // 11050 mov ecx, [12000]
            0x89, 0x41, 0x08,                    // 11056 mov [ecx+8], eax
            0xC2, 0x04, 0x00,                    // 11059 ret 4
        };
        std::memcpy(&bytes[0x104C], setter, sizeof setter);
        auto x5 = Xbe::parse(bytes);
        CHECK(x5.has_value());
        if (x5) {
            Decoder d5(*x5);
            CfgConfig declared = cc;
            declared.entries = {0x1104C};
            Cfg after_table(*x5, d5, declared);
            after_table.run();
            const auto& g = after_table.functions();
            CHECK(!g.contains(0x11040));
            CHECK(g.contains(0x1104C) && g.at(0x1104C).insns == (std::vector<uint32_t>{0x1104C, 0x11050, 0x11056, 0x11059}));
        }
    }
    {
        // A table of pointers into unaligned library code (fmod's dispatch
        // table): an entry right after a jmp nothing owns is found only so
        // (one right after a ret already was, by the data-pointer sweep).
        auto bytes = make_xbe();
        const uint8_t lib[] = {
            0xEB, 0x0E,                          // 11140 jmp 11150 (only reached through the table, if at all)
            0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3,  // 11142 mov eax, 1; ret
            0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3,  // 11148 mov eax, 2; ret
        };
        std::memcpy(&bytes[0x1140], lib, sizeof lib);
        put32(bytes, 0x1430, 0x11142);  // .rdata 12030: the table
        put32(bytes, 0x1434, 0x11148);
        auto x4 = Xbe::parse(bytes);
        CHECK(x4.has_value());
        if (x4) {
            Decoder d4(*x4);
            CfgConfig lc = cc;
            lc.aligned_regions = {{0x11000, 0x11140}, {0x11160, 0x11400}};
            Cfg plain(*x4, d4, lc);
            plain.run();
            CHECK(!plain.functions().contains(0x11142) && plain.functions().contains(0x11148));
            lc.library_tables = {{0x11140, 0x11160}};
            Cfg tables(*x4, d4, lc);
            tables.run();
            const auto& g = tables.functions();
            CHECK(g.contains(0x11142) && g.contains(0x11148));
            CHECK(g.size() == plain.functions().size() + 1);
        }
    }
    if (f.contains(0x11010)) {
        auto& fn = f.at(0x11010);
        CHECK(fn.jtabs.size() == 1);
        if (!fn.jtabs.empty()) {
            CHECK(fn.jtabs[0].how == "cmp" && fn.jtabs[0].bounded);
            CHECK((fn.jtabs[0].targets == std::vector<uint32_t>{0x11020, 0x11023, 0x11026}));
            CHECK(fn.jtabs[0].entries.size() == 3);
        }
        CHECK(fn.insns.size() == 10);
    }
    if (f.contains(0x11100)) {
        auto& fn = f.at(0x11100);
        CHECK(fn.jtabs.size() == 1);
        if (!fn.jtabs.empty()) {
            CHECK(fn.jtabs[0].how == "cmp+bytetable");
            CHECK(fn.jtabs[0].index_table == 0x11200 && fn.jtabs[0].index_count == 0x84);
            CHECK((fn.jtabs[0].entries == std::vector<uint32_t>{0x11119, 0x1111C}));
        }
    }

    {
        // The summary's share of non-padding bytes decoded: an immediate
        // made of 0x90 bytes is code, not padding (it read 300% here).
        auto bytes = make_xbe();
        std::fill(bytes.begin() + 0x1000, bytes.begin() + 0x1400, uint8_t(0xCC));
        constexpr std::array<uint8_t, 6> code = {0xB8, 0x90, 0x90, 0x90, 0x90, 0xC3};  // mov eax, 0x90909090; ret
        std::copy(code.begin(), code.end(), bytes.begin() + 0x1000);
        auto x5 = Xbe::parse(bytes);
        CHECK(x5.has_value());
        if (x5) {
            Decoder d5(*x5);
            Cfg c5(*x5, d5, cc);
            c5.run();
            const std::string summary = c5.summary();
            CHECK(summary.contains(" /     1024  (100.0% of non-pad)"));
        }
    }

    // ---------------------------------------------------------------- SSE NaN rules (x86, host-independent)
    {
        using namespace qilin::rt;
        const uint32_t qa = 0x7FC00001u, qb = 0xFFC00002u, sa = 0x7F800003u;  // QNaN, QNaN, SNaN
        CHECK(addss(qa, qb) == qa);                  // both NaN: the first operand's
        CHECK(subss(qb, qa) == qb);
        CHECK(mulss(0x3F800000u, qb) == qb);         // one NaN: that one
        CHECK(divss(sa, 0x3F800000u) == 0x7FC00003u);  // SNaN: quietened
        CHECK(addss(0x7F800000u, 0xFF800000u) == 0xFFC00000u);  // inf - inf: default NaN
        CHECK(mulss(0u, 0x7F800000u) == 0xFFC00000u);          // 0 * inf
        CHECK(divss(0u, 0u) == 0xFFC00000u);                   // 0 / 0
        CHECK(sqrtss(0xBF800000u) == 0xFFC00000u);             // sqrt(-1)
        CHECK(sqrtss(sa) == 0x7FC00003u);
        CHECK(addss(0x3F800000u, 0x40000000u) == 0x40400000u);  // 1 + 2 = 3
    }

    // ---------------------------------------------------------------- x87 transcendentals: the same bits on every host
    {
        // Correctly rounded results from mpmath (tools/check/x87/transcendental.py --golden).
        // CI runs these on every platform, so a host whose arithmetic differs fails here.
        namespace rt = qilin::rt;
        const std::pair<uint64_t, uint64_t> golden[] = {
        {rt::dbits(rt::fsin(rt::dfrom(0x3FE0000000000000ull))), 0x3FDEAEE8744B05F0ull},  // fsin(0.5) = 0.479425538604203
        {rt::dbits(rt::fsin(rt::dfrom(0xC008000000000000ull))), 0xBFC210386DB6D55Bull},  // fsin(-3.0) = -0.1411200080598672
        {rt::dbits(rt::fsin(rt::dfrom(0x412E848000000000ull))), 0xBFD6664B2568D867ull},  // fsin(1000000.0) = -0.34999350217129294
        {rt::dbits(rt::fsin(rt::dfrom(0x400921FB54442D18ull))), 0x3CA1A62633145C07ull},  // fsin(3.141592653589793) = 1.2246467991473532e-16
        {rt::dbits(rt::fsin(rt::dfrom(0x43DFFFFFFFFFFFFFull))), 0x3FEFA7299B17573Dull},  // fsin(9.223372036854775e+18) = 0.989155581390811
        {rt::dbits(rt::fsin(rt::dfrom(0x0170000000000000ull))), 0x0170000000000000ull},  // fsin(9.332636185032189e-302) = 9.332636185032189e-302
        {rt::dbits(rt::fsin(rt::dfrom(0x4076300000000000ull))), 0xBEFF9BD0307D1DE3ull},  // fsin(355.0) = -3.014435335948845e-05
        {rt::dbits(rt::fsin(rt::dfrom(0x413921FB54442D18ull))), 0xBDD1A62633145C07ull},  // fsin(1647099.3291652855) = -6.420676210313675e-11
        {rt::dbits(rt::fsin(rt::dfrom(0x4336AC5B262CA1FFull))), 0xBFE29E22E425CB7Dull},  // fsin(6381956970095103.0) = -0.5818037467964668
        {rt::dbits(rt::fcos(rt::dfrom(0x3FE0000000000000ull))), 0x3FEC1528065B7D50ull},  // fcos(0.5) = 0.8775825618903728
        {rt::dbits(rt::fcos(rt::dfrom(0x3FF921FB54442D18ull))), 0x3C91A62633145C07ull},  // fcos(1.5707963267948966) = 6.123233995736766e-17
        {rt::dbits(rt::fcos(rt::dfrom(0x4036000000000000ull))), 0xBFEFFFADD8D4ACDAull},  // fcos(22.0) = -0.9999608263946371
        {rt::dbits(rt::fcos(rt::dfrom(0x430C6BF526340000ull))), 0xBFE06C154609D33Full},  // fcos(1000000000000000.0) = -0.5131937377869703
        {rt::dbits(rt::fcos(rt::dfrom(0xC01C000000000000ull))), 0x3FE81FF79ED92017ull},  // fcos(-7.0) = 0.7539022543433046
        {rt::dbits(rt::fcos(rt::dfrom(0x427921FB5445D85Aull))), 0xBEE19DC06A22DBBCull},  // fcos(1727108826205.522) = -8.400066978315561e-06
        {rt::dbits(rt::ftan(rt::dfrom(0x3FE8000000000000ull))), 0x3FEDCFA36110EEECull},  // ftan(0.75) = 0.9315964599440725
        {rt::dbits(rt::ftan(rt::dfrom(0x3FF921FB54442D18ull))), 0x434D02967C31CDB5ull},  // ftan(1.5707963267948966) = 1.633123935319537e+16
        {rt::dbits(rt::ftan(rt::dfrom(0xC059000000000000ull))), 0x3FE2CA74D62B5D38ull},  // ftan(-100.0) = 0.5872139151569291
        {rt::dbits(rt::ftan(rt::dfrom(0x4202A05F20000000ull))), 0xBFE1DE000F443F50ull},  // ftan(10000000000.0) = -0.5583496378112418
        {rt::dbits(rt::fpatan(rt::dfrom(0x3FF0000000000000ull), rt::dfrom(0x3FF0000000000000ull))), 0x3FE921FB54442D18ull},  // fpatan(1.0, 1.0) = 0.7853981633974483
        {rt::dbits(rt::fpatan(rt::dfrom(0xC004000000000000ull), rt::dfrom(0x4008000000000000ull))), 0xBFE63B4BC3F16A8Aull},  // fpatan(-2.5, 3.0) = -0.6947382761967031
        {rt::dbits(rt::fpatan(rt::dfrom(0x01A56E1FC2F8F359ull), rt::dfrom(0xBFF0000000000000ull))), 0x400921FB54442D18ull},  // fpatan(1e-300, -1.0) = 3.141592653589793
        {rt::dbits(rt::fpatan(rt::dfrom(0x4008000000000000ull), rt::dfrom(0xBDDB7CDFD9D7BDBBull))), 0x3FF921FB54467780ull},  // fpatan(3.0, -1e-10) = 1.57079632682823
        {rt::dbits(rt::fpatan(rt::dfrom(0x0000000000004000ull), rt::dfrom(0x0000000000000010ull))), 0x3FF91DFB5459826Dull},  // fpatan(8.095e-320, 8e-323) = 1.5698197646053373
        {rt::dbits(rt::fpatan(rt::dfrom(0x16687E92154EF7ACull), rt::dfrom(0x54B249AD2594C37Dull))), 0x01A56E1FC2F8F359ull},  // fpatan(1e-200, 1e+100) = 1e-300
        {rt::dbits(rt::fpatan(rt::dfrom(0xBFF0000000000000ull), rt::dfrom(0xBFF0000000000000ull))), 0xC002D97C7F3321D2ull},  // fpatan(-1.0, -1.0) = -2.356194490192345
        {rt::dbits(rt::fpatan(rt::dfrom(0x01A56E1FC2F8F359ull), rt::dfrom(0x4202A05F20000000ull))), 0x000012688B70E62Bull},  // fpatan(1e-300, 10000000000.0) = 1e-310
        {rt::dbits(rt::fyl2x(rt::dfrom(0x3FF0000000000000ull), rt::dfrom(0x4008000000000000ull))), 0x3FF95C01A39FBD68ull},  // fyl2x(1.0, 3.0) = 1.584962500721156
        {rt::dbits(rt::fyl2x(rt::dfrom(0xC004000000000000ull), rt::dfrom(0x3FB999999999999Aull))), 0x40209C1165EC0627ull},  // fyl2x(-2.5, 0.1) = 8.304820237218406
        {rt::dbits(rt::fyl2x(rt::dfrom(0x4008000000000000ull), rt::dfrom(0x3FF0000000000001ull))), 0x3CD14FF58BE0A23Eull},  // fyl2x(3.0, 1.0000000000000002) = 9.610279511444752e-16
        {rt::dbits(rt::fyl2x(rt::dfrom(0x000012688B70E62Bull), rt::dfrom(0x401C000000000000ull))), 0x000033ADC918D1D7ull},  // fyl2x(1e-310, 7.0) = 2.8073549220576e-310
        {rt::dbits(rt::fyl2x(rt::dfrom(0x7E5DDD4BAA009303ull), rt::dfrom(0x01A56E1FC2F8F359ull))), 0xFEFD109028C6770Eull},  // fyl2x(5e+300, 1e-300) = -4.9828921423310436e+303
        {rt::dbits(rt::fyl2x(rt::dfrom(0x3FE0000000000000ull), rt::dfrom(0x0000000000000001ull))), 0xC080C80000000000ull},  // fyl2x(0.5, 5e-324) = -537.0
        {rt::dbits(rt::fyl2x(rt::dfrom(0x3FF0000000000000ull), rt::dfrom(0x3FEFFFFFFFFFFFFFull))), 0xBCA71547652B82FEull},  // fyl2x(1.0, 0.9999999999999999) = -1.6017132519074588e-16
        {rt::dbits(rt::f2xm1(rt::dfrom(0x3FE0000000000000ull))), 0x3FDA827999FCEF32ull},  // f2xm1(0.5) = 0.41421356237309503
        {rt::dbits(rt::f2xm1(rt::dfrom(0xBFE0000000000000ull))), 0xBFD2BEC333018867ull},  // f2xm1(-0.5) = -0.2928932188134525
        {rt::dbits(rt::f2xm1(rt::dfrom(0x3FF0000000000000ull))), 0x3FF0000000000000ull},  // f2xm1(1.0) = 1.0
        {rt::dbits(rt::f2xm1(rt::dfrom(0xBFF0000000000000ull))), 0xBFE0000000000000ull},  // f2xm1(-1.0) = -0.5
        {rt::dbits(rt::f2xm1(rt::dfrom(0x3B90000000000000ull))), 0x3B862E42FEFA39EFull},  // f2xm1(8.470329472543003e-22) = 5.871184992306991e-22
        {rt::dbits(rt::f2xm1(rt::dfrom(0x8000000000000010ull))), 0x800000000000000Bull},  // f2xm1(-8e-323) = -5.4e-323
        {rt::dbits(rt::f2xm1(rt::dfrom(0x3FA0000000000000ull))), 0x3F966C34C5615D0Full},  // f2xm1(0.03125) = 0.02189714865411668
        {rt::dbits(rt::f2xm1(rt::dfrom(0xBF90000000000000ull))), 0xBF860F9F985BC9F4ull},  // f2xm1(-0.015625) = -0.010771986806024515
        {rt::dbits(rt::f2xm1(rt::dfrom(0x3FEFFFFFFFFFFFFFull))), 0x3FEFFFFFFFFFFFFFull},  // f2xm1(0.9999999999999999) = 0.9999999999999999
        {rt::dbits(rt::f2xm1(rt::dfrom(0x408FFC0000000000ull))), 0x7FE6A09E667F3BCDull},  // f2xm1(1023.5) = 1.2711610061536464e+308
        {rt::dbits(rt::f2xm1(rt::dfrom(0xC04B800000000000ull))), 0xBFF0000000000000ull},  // f2xm1(-55.0) = -1.0
        };
        for (size_t k = 0; k < std::size(golden); ++k)
            if (golden[k].first != golden[k].second) {
                std::println(stderr, "x87 transcendental vector {}: got {:016X}, want {:016X}", k, golden[k].first, golden[k].second);
                CHECK(false);
            }
        // Special operands follow the x87 tables.
        CHECK(rt::dbits(rt::fsin(rt::dfrom(0x8000000000000000ull))) == 0x8000000000000000ull);  // sin(-0) = -0
        CHECK(rt::dbits(rt::fsin(rt::dfrom(0x7FF0000000000000ull))) == rt::kX87Indefinite);   // sin(inf): invalid
        CHECK(rt::dbits(rt::fpatan(rt::dfrom(0x8000000000000000ull), -1.0)) == 0xC00921FB54442D18ull);  // atan2(-0, -1) = -pi
        CHECK(rt::fpatan(-1.0, 0.0) == -0x1.921fb54442d18p+0);
        CHECK(rt::fyl2x(2.0, 0.0) == -rt::dfrom(0x7FF0000000000000ull));                     // 2 log2(0) = -inf
        CHECK(rt::dbits(rt::f2xm1(rt::dfrom(0x8000000000000000ull))) == 0x8000000000000000ull);  // 2^-0 - 1 = -0
        CHECK(rt::f2xm1(-rt::dfrom(0x7FF0000000000000ull)) == -1.0);
        CHECK(rt::fscale(3.0, 4.9) == 48.0 && rt::fscale(3.0, -2.5) == 0.75);  // the scale is truncated
        CHECK(rt::dbits(rt::fscale(0.0, rt::dfrom(0x7FF0000000000000ull))) == rt::kX87Indefinite);  // 0 * 2^inf
        CHECK(rt::frndint(0x027F, 2.5) == 2.0 && rt::frndint(0x067F, 2.5) == 2.0 && rt::frndint(0x0A7F, 2.5) == 3.0 &&
              rt::frndint(0x0E7F, -2.5) == -2.0);  // nearest-even, down, up, toward zero
        CHECK(rt::fist64(0x027F, -3.5) == uint64_t(-4) && rt::fist64(0x027F, 1e19) == 0x8000000000000000ull);
        CHECK(rt::fxam_codes(0, true, 0.0) == 0x4100u && rt::fxam_codes(0, false, -1.0) == 0x0600u &&
              rt::fxam_codes(0, false, 0.0) == 0x4000u && rt::fxam_codes(0, false, 1e-310) == 0x0400u &&
              rt::fxam_codes(0x4700, false, rt::dfrom(0x7FF0000000000000ull)) == 0x0500u);
        {
            std::vector<uint8_t> mem(256);
            const rt::Mem m{mem.data(), mem.size()};
            for (double v : {1.0, -0.0, 1e-310, -3.25e300, rt::dfrom(0x7FF0000000000000ull), rt::dfrom(0x7FF8000000000123ull)}) {
                rt::st80(m, 0, v, 0);
                CHECK(rt::dbits(rt::fld80(rt::ld64(m, 0, 0), rt::ld16(m, 8, 0))) == rt::dbits(v));
            }
            CHECK(rt::ld16(m, 8, 0) == 0x7FFF);  // the NaN stored last
            double st[8] = {1, 2, 3, 4, 5, 6, 7, 8};
            uint32_t top = 3, tag = 0b00011000, cw = 0x027F, sw = 0x4100;
            rt::fnsave(m, 0, st, top, tag, cw, sw, 0);
            CHECK(cw == 0x037F && sw == 0 && tag == 0 && top == 0);  // fninit
            CHECK(rt::ld32(m, 4, 0) == (0x4100u | 3u << 11) && rt::ld32(m, 8, 0) == 0xFC3Fu);  // TOP in the status word; tags 3 and 4 valid
            for (double& v : st) v = 0;
            rt::frstor(m, 0, st, top, tag, cw, sw, 0);
            CHECK(cw == 0x027F && sw == 0x4100 && tag == 0b00011000 && top == 3 && st[3] == 4.0 && st[4] == 5.0 && st[2] == 3.0);
            rt::st16(m, 94, 0xBEEF, 0);
            rt::fnsave<true>(m, 0, st, top, tag, cw, sw, 0);
            CHECK(rt::ld16(m, 94, 0) == 0xBEEF && rt::ld16(m, 2, 0) == 0x5900 && rt::ld16(m, 4, 0) == 0xFC3F);
            for (double& v : st) v = 0;
            rt::frstor<true>(m, 0, st, top, tag, cw, sw, 0);
            CHECK(cw == 0x027F && sw == 0x4100 && tag == 0b00011000 && top == 3 && st[3] == 4.0 && st[4] == 5.0);
            cw = 0x0740;
            rt::st16(m, 14, 0xCAFE, 0);
            rt::fnstenv<true>(m, 0, st, top, tag, cw, sw, 0);
            CHECK(cw == 0x077F && rt::ld16(m, 0, 0) == 0x0740 && rt::ld16(m, 14, 0) == 0xCAFE);
            rt::fninit(top, tag, cw, sw);
            CHECK(cw == 0x037F && sw == 0 && tag == 0 && top == 0);
            rt::fldenv<true>(m, 0, top, tag, cw, sw, 0);
            CHECK(cw == 0x0740 && sw == 0x4100 && tag == 0b00011000 && top == 3 && st[3] == 4.0);
        }
        CHECK(rt::dbits(rt::fyl2x(0.0, 0.0)) == rt::kX87Indefinite);                          // 0 log2(0): invalid
        CHECK(rt::dbits(rt::fyl2x(1.0, -2.0)) == rt::kX87Indefinite);                         // log2 of a negative
        CHECK(rt::dbits(rt::fyl2x(rt::dfrom(0x8000000000000000ull), 0.5)) == 0x0000000000000000ull);  // -0 * log2(0.5) = +0
    }
    // ---------------------------------------------------------------- x87 arithmetic (24-bit precision control)
    {
        using namespace qilin::rt;
        constexpr uint32_t pc24 = 0x007F, pc53 = 0x027F;
        auto D = [](uint64_t b) { return dfrom(b); };
        // Ties after the first rounding: the round-to-odd path gets these right.
        CHECK(dbits(fadd(pc24, D(0x41c5696f50000000ull), D(0x3dcedeb160000000ull))) == 0x41c5696f60000000ull);
        CHECK(dbits(fadd(pc24, D(0xb9cd634e6eb1a730ull), D(0x417f26e8f0000000ull))) == 0x417f26e8e0000000ull);
        CHECK(dbits(fsub(pc24, D(0x41a204f570000000ull), D(0x3c101b5ba0000000ull))) == 0x41a204f560000000ull);
        CHECK(dbits(fsub(pc24, D(0x3ba858a5a0000000ull), D(0xc1b8cf60d0000000ull))) == 0x41b8cf60e0000000ull);
        // 53-bit precision control: plain double arithmetic.
        CHECK(fadd(pc53, D(0x41c5696f50000000ull), D(0x3dcedeb160000000ull)) ==
              D(0x41c5696f50000000ull) + D(0x3dcedeb160000000ull));
        CHECK(dbits(fsqrt(pc24, 2.0)) == 0x3FF6A09E60000000ull);  // sqrt(2) to 24 bits
        CHECK(dbits(fmul(pc24, 3.0, 1.0 / 3.0)) == 0x3FF0000000000000ull);
        // Exponent range stays the register's: no overflow at FLT_MAX.
        CHECK(std::isfinite(fmul(pc24, double(3.0e38f), 10.0)) && fmul(pc24, double(3.0e38f), 10.0) > 1e39);
        // NaN rules: indefinite for invalid operations; larger payload; QNaN beats SNaN.
        CHECK(dbits(fadd(pc24, INFINITY, -INFINITY)) == kX87Indefinite);
        CHECK(dbits(fdiv(pc24, 0.0, 0.0)) == kX87Indefinite);
        // A finite number of more than 24 bits over an infinity: a zero with the quotient's sign.
        CHECK(dbits(fdiv(pc24, -1.0 / 3.0, INFINITY)) == dbits(-0.0) && dbits(fdiv(pc24, -1.0 / 3.0, -INFINITY)) == 0);
        CHECK(dbits(fdiv_m32(pc24, 1.0 / 3.0, 0xFF800000u)) == dbits(-0.0) && dbits(fdiv_m32(pc24, -1.0 / 3.0, 0xFF800000u)) == 0);
        CHECK(dbits(fsqrt(pc24, -1.0)) == kX87Indefinite);
        CHECK(dbits(fadd(pc24, D(0x7FF8000000000001ull), D(0xFFF8000000000002ull))) == 0xFFF8000000000002ull);
        CHECK(dbits(fmul(pc24, D(0x7FF0000000000005ull), D(0x7FF8000000000001ull))) == 0x7FF8000000000001ull);
        CHECK(dbits(fsub(pc24, 1.0, D(0x7FF0000000000005ull))) == 0x7FF8000000000005ull);  // SNaN quietened
        // Memory conversions.
        CHECK(is_snan64(dbits(f32_raw(0x7F800001u))) && !is_snan64(dbits(fld32(0x7F800001u))));
        CHECK(fst32(1.0 + 0x1p-24) == 0x3F800000u);         // tie to even
        CHECK(fst32(1.0 + 0x1p-24 + 0x1p-50) == 0x3F800001u);
        CHECK(fst32(0x077F, 1.0 + 0x1p-23 + 0x1p-25) == 0x3F800001u);
        CHECK(fst32(0x0B7F, 1.0 + 0x1p-25) == 0x3F800001u);
        CHECK(fst32(0x0F7F, -0x1p-150) == 0x80000000u);
        CHECK(fst32(0x0F7F, -1e39) == 0xFF7FFFFFu);
        CHECK(rt::dbits(rt::fld80(0x8000000000000801ull, 15360)) == 0x0008000000000001ull);
        CHECK(rt::dbits(rt::fld80(0x8000000000000800ull, 15360)) == 0x0008000000000000ull);
        CHECK(rt::dbits(rt::fld80(0x8000000000000001ull, 15308)) == 1ull);
        CHECK(fst32(1e39) == 0x7F800000u);                  // overflow to infinity
        CHECK(fst32(dfrom(0xFFF8000000000000ull)) == 0xFFC00000u);
        // The lifter's shortcuts give the same bits as the general forms:
        // the operands it proved narrow (N; narrow24 or a NaN) skip their
        // test, a float operand from memory is converted by the host
        // (x87_m32), and fld32, fst32 and f32_cmp test the converted value.
        {
            uint64_t s = 0x9E3779B97F4A7C15ull;
            auto next = [&s] { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; };
            auto f32bits = [&]() -> uint32_t {  // floats of every class: normal, subnormal, zero, infinite, NaN
                const uint32_t r = uint32_t(next());
                switch (r & 7u) {
                    case 0: return (r & 0x80000000u) | 0x7F800000u | ((r >> 3) & 0x7FFFFFu);  // NaN or infinity
                    case 1: return (r & 0x80000000u) | ((r >> 3) & 0x7FFFFFu);                // subnormal or zero
                    case 2: return (r & 0x80000000u) | 0x3F800000u | ((r >> 8) & 0xFFFFu);    // near 1: ties
                    default: return r;
                }
            };
            auto value = [&]() -> double {  // register values: narrow ones, wide ones, NaNs both ways, specials
                const uint64_t r = next();
                switch (r & 7u) {
                    case 0: return dfrom(r | 0x7FF0000000000000ull);                    // NaN or infinity, any payload
                    case 1: return dfrom(r & 0x800FFFFFFFFFFFFFull);                    // double subnormal
                    case 2: return dfrom((r & 0x800FFFFFE0000000ull) | ((0x47Eull + (r >> 61)) << 52));  // narrow, past float's range
                    case 3: return dfrom((r & 0x800FFFFFE0000000ull) | (((r >> 40) & 0x7FFull) << 52));   // narrow, any exponent
                    case 4: return dfrom(r);                                            // anything
                    default: return f32_raw(f32bits());                                 // a float's value
                }
            };
            auto same = [](double xa, double xb) { return dbits(xa) == dbits(xb); };
            auto old_op = [](int op, uint32_t cw, double a, double b) {  // the forms before the shortcuts
                const double r = op == 0 ? a + b : op == 1 ? a - b : op == 2 ? a * b : a / b;
                if (x87_common(cw, a, b, r)) return round24(r);
                if (x87_plain(cw, r)) return r;
                return op == 0 ? fadd_all(cw, a, b, r) : op == 1 ? fsub_all(cw, a, b, r) : op == 2 ? fmul_all(cw, a, b, r)
                                                                                                   : fdiv_all(cw, a, b, r);
            };
            auto ok = [](double xv) { return narrow24(xv) || xv != xv; };
            int bad = 0;
            for (int t = 0; t < 400000; ++t) {
                const uint32_t cw = (t & 3) == 3 ? 0x027Fu : (t & 7) == 2 ? 0x037Fu : 0x007Fu;
                const double a = value(), b = value();
                const uint32_t u = f32bits();
                const int op = int(next() & 3u);
                auto pick = [&]<unsigned N>(double xa, double xb) {
                    return op == 0 ? fadd<N>(cw, xa, xb) : op == 1 ? fsub<N>(cw, xa, xb) : op == 2 ? fmul<N>(cw, xa, xb) : fdiv<N>(cw, xa, xb);
                };
                auto pick_m32 = [&]<unsigned N>(double xa) {
                    return op == 0 ? fadd_m32<N>(cw, xa, u) : op == 1 ? fsub_m32<N>(cw, xa, u) : op == 2 ? fmul_m32<N>(cw, xa, u)
                                                                                                     : fdiv_m32<N>(cw, xa, u);
                };
                const double want = old_op(op, cw, a, b);
                if (!same(pick.template operator()<0>(a, b), want)) ++bad;
                if (ok(a) && !same(pick.template operator()<kNarrowA>(a, b), want)) ++bad;
                if (ok(b) && !same(pick.template operator()<kNarrowB>(a, b), want)) ++bad;
                if (ok(a) && ok(b) && !same(pick.template operator()<kNarrowA | kNarrowB>(a, b), want)) ++bad;
                // A float from memory: a op m32, and m32 op a.
                const double l = f32_raw(u), fwd = old_op(op, cw, a, l), rev = old_op(op, cw, l, a);
                if (!same(pick_m32.template operator()<0>(a), fwd) || (ok(a) && !same(pick_m32.template operator()<kNarrowA>(a), fwd))) ++bad;
                if (op == 1 && (!same(fsubr_m32(cw, a, u), rev) || (ok(a) && !same(fsubr_m32<kNarrowA>(cw, a, u), rev)))) ++bad;
                if (op == 3 && (!same(fdivr_m32(cw, a, u), rev) || (ok(a) && !same(fdivr_m32<kNarrowA>(cw, a, u), rev)))) ++bad;
                // fsqrt, the memory conversions, the compare's operand.
                const double sq = std::sqrt(a);
                const double sq_old = x87_common(cw, a, 0.0, sq) ? round24(sq) : x87_plain(cw, sq) ? sq : fsqrt_all(cw, a, sq);
                if (!same(fsqrt(cw, a), sq_old) || (ok(a) && !same(fsqrt<kNarrowA>(cw, a), sq_old))) ++bad;
                if (!same(fld32(u), l == l ? l : quiet64(l))) ++bad;
                const uint64_t ab = dbits(a);
                if (fst32(a) != (is_nan64(ab) ? uint32_t(ab >> 63) << 31 | 0x7FC00000u | uint32_t((ab >> 29) & 0x3FFFFFu) : u32(float(a)))) ++bad;
                if (fcom_codes(0x0200u, a, f32_cmp(u)) != fcom_codes(0x0200u, a, l)) ++bad;
            }
            CHECK(bad == 0);
            // fsincos from one reduction: fsin's and fcos's bits, near multiples of pi/2 too (in range: below 2^63).
            int bad_sc = 0;
            for (int t = 0; t < 20000; ++t) {
                const double xs = t % 3 == 0 ? value()
                                 : t % 3 == 1 ? double(int(next() % 64) - 32) * 0x1.921fb54442d18p+0 + dfrom(next() & 0x3E0FFFFFFFFFFFFFull)
                                              : dfrom(((next() % 0x7Eull) + 0x3C0ull) << 52 | (next() & 0x800FFFFFFFFFFFFFull));
                if (!x87_trig_in_range(xs) || (finite64(xs) && std::fabs(xs) >= 0x1p63)) continue;
                double cv = 0.0;
                const double sv = fsincos(xs, cv);
                if (!same(sv, fsin(xs)) || !same(cv, fcos(xs))) ++bad_sc;
            }
            CHECK(bad_sc == 0);
        }
        // Compares and integer stores.
        CHECK(fcom_codes(0, 1.0, 2.0) == 0x0100u && fcom_codes(0, 2.0, 1.0) == 0u && fcom_codes(0, 1.0, 1.0) == 0x4000u);
        CHECK(fcom_codes(0x0200u, NAN, 1.0) == 0x4500u);
        CHECK(fist32(0x037F, 2.5) == 2u && fist32(0x0F7F, 2.5) == 2u && fist32(0x077F, -2.5) == uint32_t(-3) &&
              fist32(0x0B7F, 2.1) == 3u);
        CHECK(fist32(0x037F, 3e9) == 0x80000000u);
        CHECK(rt::fist16(0x037F, 2.5) == 2 && rt::fist16(0x077F, -2.5) == uint16_t(-3));
        CHECK(rt::fist16(0x037F, 32768.0) == 0x8000u && rt::fist16(0x037F, -32769.0) == 0x8000u);
    }

    // ---------------------------------------------------------------- lifter
    Lifter lifter(dec);
    if (f.contains(0x11360)) {
        auto r = lifter.lift(f.at(0x11360));
        CHECK(r.has_value());
        if (r) {
            CHECK(r->contains("rt::rep_movs_back(m, esi, edi, ecx, 4u, 0x11361u);"));  // DF = 1 after std
            CHECK(r->contains("rt::rep_compare8(m, esi, edi, ecx, a, b, 0x11366u)") &&
                  r->contains("if (ran) {") && r->contains("zf = r == 0;"));
        }
    }
    if (f.contains(0x11370)) {
        auto r = lifter.lift(f.at(0x11370));
        CHECK(r.has_value());
        if (r) {
            // The stack in locals: ST(k) at depth d is fr{(k - d) & 7}, fr{j} register c.ftop + j;
            // the tags relative to TOP, in the Context as here.
            CHECK(r->contains("    [[maybe_unused]] uint32_t fb = c.ftop;\n    [[maybe_unused]] uint32_t rtag = c.ftag;\n"));
            CHECK(r->contains("double fr6 = 0.0, fr7 = 0.0;"));  // both written before they are read: not loaded
            // A register plus a small displacement: added in 64 bits by the helper (rt::kDispMax).
            CHECK(r->contains("{ const double v_ = rt::fld32(rt::ld32(m, esp, 0x4u, 0x11370u)); fr7 = v_; rtag |= 0x80u; }"));
            // fld m32 makes a narrow value; a float operand from memory is converted by the helper.
            CHECK(r->contains("fr7 = rt::fmul_m32<1u>(fpcw, fr7, rt::ld32(m, esp, 0x8u, 0x11374u));"));
            CHECK(r->contains("{ const double v_ = fr7; fr6 = v_; rtag |= 0x40u; }"));  // fld st0
            CHECK(r->contains("fr7 = rt::fadd<3u>(fpcw, fr7, fr6);") && r->contains("rtag &= 0xBFu;"));  // both narrow (fld st0 copies)
            CHECK(r->contains("const double a_ = fr6, b_ = fr7;"));
            CHECK(r->contains("k_be = !(a_ > b_);"));  // fcomip; jbe: one test, a NaN below
            CHECK(r->contains("fr7 = rt::dfrom(rt::dbits(fr7) ^ 0x8000000000000000ull);"));
            // The return value stays on the x87 stack: TOP one below the base, the tags shifted by one.
            CHECK(r->contains("esp += 4u; c.esp = esp; c.st[(fb + 6u) & 7u] = fr6; c.st[(fb + 7u) & 7u] = fr7; "
                              "c.ftop = (fb - 1u) & 7u; c.ftag = rt::tag_rotl(rtag, 1u); return;"));
            CHECK(!r->contains("<< fb") && !r->contains(">> fb"));  // no shift by TOP at run time
            CHECK(!r->contains("ST(") && !r->contains("ftop = (ftop"));
        }
    }
    if (f.contains(0x11390)) {
        auto r = lifter.lift(f.at(0x11390));
        CHECK(r.has_value());
        if (r) {
            CHECK(r->contains("eax = rt::ld32(m, uint32_t(c.fs_base), 0x11397u);"));
            CHECK(r->contains("rt::st32(m, uint32_t(c.fs_base), esp, 0x1139Eu);"));
            CHECK(r->contains("rt::st32(m, uint32_t(c.fs_base), ecx, 0x113A8u);"));
            CHECK(r->contains("eax = rt::ld32(m, uint32_t(c.fs_base + ecx + 0x18u), 0x113AFu);"));  // fs: the 32-bit sum
        }
    } else CHECK(false);
    if (f.contains(0x113C0)) {
        auto r = lifter.lift(f.at(0x113C0));
        CHECK(r.has_value());
        if (r) {
            CHECK(r->contains("const uint32_t r = (a << n) | (b >> (32u - n));"));  // shld
            CHECK(r->contains("const uint32_t n = (ecx & 31u);") && r->contains("const uint32_t r = (a >> n) | (b << (32u - n));"));
            CHECK(r->contains("const uint64_t bits = (uint64_t(cf) << 32) |"));               // rcr through carry
            CHECK(r->contains("if (ecx == 0u) { goto L_000113CE; }"));              // jecxz
            CHECK(r->contains("rt::rep_scan8(m, edi, ecx, uint8_t(a), 0x113CBu)"));  // repne scasb stops on a match
            CHECK(r->contains("ST(0u) = rt::frndint(fpcw, ST(0u));") && r->contains("ST(0u) = rt::fscale(ST(0u), ST(1u));"));
            CHECK(r->contains("fpsw = rt::fxam_codes(") && r->contains("fpsw &= 0x4700u;"));
            CHECK(r->contains("ST(0u) = rt::f2xm1(ST(0u));") && r->contains("rt::fist64(fpcw, ST(0u))"));
            CHECK(r->contains("rt::fld80(") && r->contains("rt::fnsave(m,") && r->contains("rt::frstor(m,"));
            // A negative displacement stays in the 32-bit sum (nothing guards below guest memory).
            CHECK(r->contains("rt::st64(m, uint32_t(esp + 0xFFFFFFF8u), rt::fist64(fpcw, ST(0u)), 0x113D8u);"));
        }
    } else CHECK(false);
    // A 32-bit title can explicitly branch on CX with the address-size prefix.
    {
        auto bytes = make_xbe();
        constexpr std::array<uint8_t, 5> code = {0x67, 0xE3, 0x01, 0xC3, 0xC3};
        std::copy(code.begin(), code.end(), bytes.begin() + 0x1000);
        auto image = Xbe::parse(bytes);
        CHECK(image.has_value());
        if (image) {
            Decoder cx_decoder(*image);
            const Insn* branch = cx_decoder.decode(0x11000);
            CHECK(branch && branch->mnem == ZYDIS_MNEMONIC_JCXZ && branch->implausible_reason() == nullptr &&
                  branch->rel_target() == 0x11004u);
            Function fn;
            fn.start = 0x11000;
            fn.insns = {0x11000, 0x11003, 0x11004};
            auto lifted = Lifter(cx_decoder).lift(fn);
            CHECK(lifted.has_value() && lifted->contains("if ((ecx & 0xFFFFu) == 0u) { goto L_00011004; }"));
        }
    }
    // Registers written by implicit operands (writes_reg: the switch-bound
    // walk and the value ranges stop at them), and F2 on movs and stos, which
    // repeats them as F3 does (Zydis marks it repne there).
    {
        auto bytes = make_xbe();
        constexpr std::array<uint8_t, 19> code = {
            0x66, 0x98,        // 11000 cbw
            0x66, 0x99,        // 11002 cwd
            0xD7,              // 11004 xlat
            0x0F, 0xB1, 0x11,  // 11005 cmpxchg [ecx], edx
            0x0F, 0x31,        // 11008 rdtsc
            0xC9,              // 1100A leave
            0x50,              // 1100B push eax
            0x5B,              // 1100C pop ebx
            0xF2, 0xA5,        // 1100D repne movsd (rep)
            0xF2, 0xAB,        // 1100F repne stosd (rep)
            0xA5,              // 11011 movsd
            0xC3,              // 11012 ret
        };
        std::copy(code.begin(), code.end(), bytes.begin() + 0x1000);
        auto image = Xbe::parse(bytes);
        CHECK(image.has_value());
        if (image) {
            Decoder d2(*image);
            auto writes = [&](uint32_t a, ZydisRegister r) {
                const Insn* in = d2.decode(a);
                return in && writes_reg(*in, r);
            };
            CHECK(writes(0x11000, ZYDIS_REGISTER_EAX) && writes(0x11002, ZYDIS_REGISTER_EDX) && writes(0x11004, ZYDIS_REGISTER_EAX));
            CHECK(writes(0x11005, ZYDIS_REGISTER_EAX) && !writes(0x11005, ZYDIS_REGISTER_EDX) && !writes(0x11005, ZYDIS_REGISTER_ECX));
            CHECK(writes(0x11008, ZYDIS_REGISTER_EAX) && writes(0x11008, ZYDIS_REGISTER_EDX));
            CHECK(writes(0x1100A, ZYDIS_REGISTER_EBP) && writes(0x1100A, ZYDIS_REGISTER_ESP));
            CHECK(writes(0x1100B, ZYDIS_REGISTER_ESP) && !writes(0x1100B, ZYDIS_REGISTER_EAX));
            CHECK(writes(0x1100C, ZYDIS_REGISTER_ESP) && writes(0x1100C, ZYDIS_REGISTER_EBX));
            const Insn* rep_movs = d2.decode(0x1100D);
            const Insn* rep_stos = d2.decode(0x1100F);
            const Insn* movs = d2.decode(0x11011);
            CHECK(rep_movs && rep_movs->has_rep() && writes(0x1100D, ZYDIS_REGISTER_ECX));
            CHECK(rep_stos && rep_stos->has_rep() && movs && !movs->has_rep() && !writes(0x11011, ZYDIS_REGISTER_ECX));
            Function fn;
            fn.start = 0x1100D;
            fn.insns = {0x1100D, 0x1100F, 0x11011, 0x11012};
            auto lifted = Lifter(d2).lift(fn);
            CHECK(lifted.has_value() && lifted->contains("rt::rep_movs(m, esi, edi, ecx, 4u, 0x1100Du);") &&
                  lifted->contains("rt::rep_stos32(m, edi, ecx, eax, 0x1100Fu);"));
        }
    }
    {
        // The value ranges forget a register an implicit operand writes: eax
        // is 0x80 before cbw (0xFF80 after it) and 2 before a cmpxchg that
        // may load it from memory; a table jump indexed by it is unbounded.
        auto bytes = make_xbe();
        constexpr std::array<uint8_t, 29> code = {
            0xB8, 0x80, 0x00, 0x00, 0x00,              // 11000 mov eax, 0x80
            0x66, 0x98,                                // 11005 cbw
            0xFF, 0x24, 0x85, 0x00, 0x20, 0x01, 0x00,  // 11007 jmp [4*eax + 0x12000]
            0xB8, 0x02, 0x00, 0x00, 0x00,              // 1100E mov eax, 2
            0x0F, 0xB1, 0x11,                          // 11013 cmpxchg [ecx], edx
            0xFF, 0x24, 0x85, 0x00, 0x20, 0x01, 0x00,  // 11016 jmp [4*eax + 0x12000]
        };
        std::copy(code.begin(), code.end(), bytes.begin() + 0x1000);
        auto image = Xbe::parse(bytes);
        CHECK(image.has_value());
        if (image) {
            Decoder d3(*image);
            for (const auto& [lo, jump] : {std::pair{0x11000u, 0x11007u}, std::pair{0x1100Eu, 0x11016u}}) {
                std::map<uint32_t, const Insn*> insns;
                for (uint32_t a = lo; a <= jump;) {
                    const Insn* in = d3.decode(a);
                    if (!in) break;
                    insns[a] = in;
                    a = in->end();
                }
                const uint32_t entry[] = {lo}, want[] = {jump};
                const auto facts = index_ranges(*image, insns, entry, {}, want);
                CHECK(facts.contains(jump) && facts.at(jump).index.is_top());
            }
        }
    }
    {
        // A byte read from a table in a read-only section has the range of
        // the file's bytes; one in a writable section can change.
        for (const bool writable : {false, true}) {
            auto bytes = make_xbe();
            constexpr std::array<uint8_t, 17> code = {
                0x83, 0xE1, 0x01,                          // 11000 and ecx, 1
                0x0F, 0xB6, 0x81, 0x50, 0x21, 0x01, 0x00,  // 11003 movzx eax, byte [ecx + 0x12150]
                0xFF, 0x24, 0x85, 0x00, 0x20, 0x01, 0x00,  // 1100A jmp [4*eax + 0x12000]
            };
            std::copy(code.begin(), code.end(), bytes.begin() + 0x1000);
            bytes[0x1550] = 1, bytes[0x1551] = 2;
            if (writable) bytes[0x200 + 56] |= 1;
            auto image = Xbe::parse(bytes);
            CHECK(image.has_value());
            if (!image) continue;
            Decoder d3(*image);
            std::map<uint32_t, const Insn*> insns;
            for (uint32_t a : {0x11000u, 0x11003u, 0x1100Au}) insns[a] = d3.decode(a);
            const uint32_t entry[] = {0x11000}, want[] = {0x1100A};
            const auto facts = index_ranges(*image, insns, entry, {}, want);
            CHECK(facts.contains(0x1100A) && facts.at(0x1100A).index.lo == (writable ? 0u : 1u) &&
                  facts.at(0x1100A).index.hi == (writable ? 0xFFu : 2u));
        }
    }
    {
        // A table whose lowest case isn't 0 (jmp [4*ecx + 0x11320], ecx 4 to 7)
        // lies above its base: all of it is known to be a table.
        auto bytes = make_xbe();
        constexpr std::array<uint8_t, 19> code = {
            0x8B, 0x4C, 0x24, 0x04,                    // 11340 mov ecx, [esp+4]
            0x83, 0xE1, 0x03,                          // 11344 and ecx, 3
            0x83, 0xC1, 0x04,                          // 11347 add ecx, 4
            0xFF, 0x24, 0x8D, 0x20, 0x13, 0x01, 0x00,  // 1134A jmp [4*ecx + 0x11320]
            0x90, 0x90,                                // 11351
        };
        std::copy(code.begin(), code.end(), bytes.begin() + 0x1340);
        auto image = Xbe::parse(bytes);
        CHECK(image.has_value());
        if (image) {
            Decoder d3(*image);
            Cfg biased(*image, d3, cc);
            biased.run();
            const auto& fs3 = biased.functions();
            CHECK(fs3.contains(0x11340) && fs3.at(0x11340).jtabs.size() == 1);
            if (fs3.contains(0x11340) && fs3.at(0x11340).jtabs.size() == 1) {
                const auto& t = fs3.at(0x11340).jtabs[0];
                CHECK(t.first == 4 && t.data_lo() == 0x11330u && t.data_hi() == 0x11340u);
            }
            for (const auto& r : biased.coverage())
                for (const auto& g : r.unknown_spans) CHECK(g.addr + g.size <= 0x11330u || g.addr >= 0x11340u);
        }
    }
    // qilin lift's chunk files, past 999 of them too (the stale ones are
    // found by these names).
    CHECK(Lifter::chunk_name(0) == "lifted_000.cpp" && Lifter::chunk_name(42) == "lifted_042.cpp" &&
          Lifter::chunk_name(1234) == "lifted_1234.cpp");
    CHECK(Lifter::chunk_index("lifted_000.cpp") == 0 && Lifter::chunk_index("lifted_999.cpp") == 999 &&
          Lifter::chunk_index("lifted_1000.cpp") == 1000 && Lifter::chunk_index("lifted_12345.cpp") == 12345);
    CHECK(!Lifter::chunk_index("lifted_.cpp") && !Lifter::chunk_index("lifted_12.cpp") && !Lifter::chunk_index("lifted_-01.cpp") &&
          !Lifter::chunk_index("lifted_001.hpp") && !Lifter::chunk_index("lifted_0x1.cpp") && !Lifter::chunk_index("stubs.cpp") &&
          !Lifter::chunk_index("lifted_99999999999.cpp"));
    // The displacement form of the memory helpers is the 32-bit sum's access.
    {
        std::vector<uint8_t> mem(64);
        for (size_t k = 0; k < mem.size(); ++k) mem[k] = uint8_t(k * 7 + 1);
        const rt::Mem m{mem.data(), mem.size()};
        CHECK(rt::ld32(m, 4, 9u, 0) == rt::ld32(m, 13, 0) && rt::ld16(m, 1, 2u, 0) == rt::ld16(m, 3, 0) &&
              rt::ld8(m, 0, 5u, 0) == rt::ld8(m, 5, 0) && rt::ld64(m, 8, 8u, 0) == rt::ld64(m, 16, 0));
        rt::st32(m, 20, 4u, 0xA1B2C3D4u, 0);
        rt::st16(m, 30, 2u, uint16_t(0xBEEF), 0);
        rt::st8(m, 40, 1u, uint8_t(0x5A), 0);
        rt::st64(m, 40, 8u, 0x0102030405060708ull, 0);
        CHECK(rt::ld32(m, 24, 0) == 0xA1B2C3D4u && rt::ld16(m, 32, 0) == 0xBEEFu && rt::ld8(m, 41, 0) == 0x5Au &&
              rt::ld64(m, 48, 0) == 0x0102030405060708ull);
    }
    {
        // 113EB and 113EE sit off the 16-byte grid the CFG wants for entries
        // here, so they're described by hand.
        Function out, in;
        out.start = 0x113EB;
        out.insns = {0x113EB, 0x113ED};
        in.start = 0x113EE;
        in.insns = {0x113EE, 0x113F0, 0x113F1};
        CHECK(!lifter.lift(in).has_value());  // without the convention: flags read before written
        Conventions conv;
        conv.flags_out = {{0x113EBu, uint8_t{8}}};
        conv.flags_in = {{0x113EEu, uint8_t{8}}};
        Lifter with(dec, &conv);
        auto o = with.lift(out);
        CHECK(o.has_value() && o->contains("c.eflags = 0u | (zf ? 0x40u : 0u);"));
        auto i = with.lift(in);
        CHECK(i.has_value() && i->contains("zf = (c.eflags & 0x40u) != 0;"));
    }
    {
        Function lib;
        lib.start = 0x120A0;
        lib.insns = {0x120A0, 0x120A4, 0x120A7, 0x120A9, 0x120AC, 0x120AF, 0x120B2, 0x120B4, 0x120B7, 0x120BC, 0x120BF};
        auto r = lifter.lift(lib);
        CHECK(r.has_value());
        if (r) {
            CHECK(r->contains("const int32_t p = int32_t(int16_t((esi & 0xFFFFu))) * int32_t(int16_t("));  // 16-bit imul
            CHECK(r->contains("rt::set_lo16(esi, r);"));
            CHECK(r->contains("const uint32_t n0 = 5u;") && r->contains("n ? ((a << n) | (a >> (32 - n))) : a"));  // rol
            CHECK(r->contains("const uint32_t n0 = (ecx & 31u);") && r->contains("n ? ((a >> n) | (a << (32 - n))) : a"));  // ror
            CHECK(r->contains("mm0 = rt::ld64(m, uint32_t(esi), 0x120A9u);"));
            CHECK(r->contains("    uint64_t mm0 = c.mm[0]") && r->contains(" c.mm[0] = mm0;"));  // a local, stored at the exits
            CHECK(r->contains("ftop = 0u; ftag = 0xFFu;") && r->contains("ftag = 0u;"));  // MMX takes the x87 stack; emms frees it
            CHECK(r->contains("rt::st64(m, uint32_t(edi), mm0, 0x120AFu);"));
            CHECK(r->contains("rt::st128(m, uint32_t(edi), xmm0, true, 0x120B4u);"));  // movntps: aligned, as movaps
            CHECK(r->contains("rt::st64(m, uint32_t(edi), mm0, 0x120BCu);"));          // movntq: as movq
            CHECK(r->contains("eax = rt::mmio_read32(0xFE80200Cu, 0x120B7u);"));
        }
    }
    {
        // A loop that pushes each time round: TOP is one lower at its edge
        // back, where the locals and the tags turn to the depth planned at
        // its head (112C0 in lifted_tests.cpp runs such a loop).
        Function loop;
        loop.start = 0x12070;
        loop.insns = {0x12070, 0x12072, 0x12073, 0x12075};
        auto r = lifter.lift(loop);
        CHECK(r.has_value() && r->contains("goto T_00012073_00012070;") && !r->contains("ST(") &&
              r->contains("T_00012073_00012070:;\n    { const double t_[8] = {fr0, fr1, fr2, fr3, fr4, fr5, fr6, fr7}; fr0 = t_[7]; fr1 = t_[0]; ") &&
              r->contains("fb = (fb + 7u) & 7u; rtag = rt::tag_rotr(rtag, 7u); }\n    goto L_00012070;"));
        // fsincos pushes only in range: the depth isn't known at lift time,
        // and the stack stays in the Context.
        Function sincos;
        sincos.start = 0x12076;
        sincos.insns = {0x12076, 0x12078};
        r = lifter.lift(sincos);
        CHECK(r.has_value() && r->contains("ST(0u) = rt::fsincos(ST(0u), c_);") && r->contains("c.ftop = ftop;"));
        // TOP moves at run time: the tags are physical here, relative to TOP in the Context.
        CHECK(r.has_value() && r->contains("ftag = rt::ftag_phys(c.ftag, c.ftop)") && r->contains("c.ftop = ftop; c.ftag = rt::ftag_rel(ftag, c.ftop);"));
        // Out of range is a finite |x| >= 2^63: a NaN or an infinity pushes its NaN results.
        CHECK(r.has_value() && r->contains("if (rt::x87_trig_in_range(ST(0u))) {"));
        CHECK(rt::x87_trig_in_range(1.0) && rt::x87_trig_in_range(-0x1.fffffffffffffp62) && !rt::x87_trig_in_range(0x1p63) &&
              !rt::x87_trig_in_range(-0x1p100) && !rt::x87_trig_in_range(0x1.fffffffffffffp1023));
        CHECK(rt::x87_trig_in_range(rt::dfrom(0x7FF8000000000000ull)) && rt::x87_trig_in_range(rt::dfrom(0xFFF0000000000000ull)) &&
              rt::x87_trig_in_range(rt::dfrom(0x7FF0000000000000ull)));  // NaN and infinities: in range
        // The Context's tags relative to TOP: bit i is register (TOP + i) & 7.
        CHECK(rt::ftag_rel(1u << 5, 5u) == 1u && rt::ftag_phys(1u, 5u) == (1u << 5) && rt::ftag_phys(rt::ftag_rel(0x81u, 3u), 3u) == 0x81u);
        CHECK(rt::tag_rotl(0x80u, 1u) == 1u && rt::tag_rotr(1u, 1u) == 0x80u && rt::tag_rotl(0xA5u, 0u) == 0xA5u &&
              rt::tag_rotr(0xA5u, 0u) == 0xA5u);
        // A value kept over a call that returns one in ST0: written back with
        // the depth before the call, read again from the callee's TOP after it.
        Function over;
        over.start = 0x12080;
        over.insns = {0x12080, 0x12082, 0x12087, 0x12089};
        r = lifter.lift(over);
        CHECK(r.has_value());
        if (r) {
            // Stored before the call: only what was written; loaded after it: only what is read.
            CHECK(r->contains("c.esp = esp; c.st[(fb + 7u) & 7u] = fr7; c.ftop = (fb - 1u) & 7u; c.ftag = rt::tag_rotl(rtag, 1u); "
                              "fn_00011370(c); esp = c.esp; fpcw = c.fpcw; fb = c.ftop; rtag = c.ftag; "
                              "fr0 = c.st[(fb + 0u) & 7u]; fr1 = c.st[(fb + 1u) & 7u]; rt::check_return(c, 0x12087u, 0x12082u);"));
            CHECK(r->contains("double fr0 = 0.0, fr1 = 0.0, fr7 = 0.0;"));
            CHECK(r->contains("fr1 = rt::fadd(fpcw, fr1, fr0);"));
            // One below the base: the caller's TOP.
            CHECK(r->contains("c.esp = esp; c.st[(fb + 1u) & 7u] = fr1; c.ftop = (fb - 7u) & 7u; c.ftag = rt::tag_rotl(rtag, 7u); return;"));
        }
        // Nothing pushed, popped or tagged since entry: TOP and the tags in
        // the Context are already the guest's at the call, not stored again.
        Function clean;
        clean.start = 0x12082;
        clean.insns = {0x12082, 0x12087, 0x12089};
        r = lifter.lift(clean);
        CHECK(r.has_value());
        if (r) {
            CHECK(r->contains("rt::st32(m, esp, 0x12087u, 0x12082u); c.esp = esp; fn_00011370(c); esp = c.esp; fpcw = c.fpcw; "
                              "fb = c.ftop; rtag = c.ftag; fr0 = c.st[(fb + 0u) & 7u]; fr1 = c.st[(fb + 1u) & 7u];"));
            CHECK(r->contains("c.st[(fb + 1u) & 7u] = fr1; c.ftop = (fb - 7u) & 7u; c.ftag = rt::tag_rotl(rtag, 7u); return;"));
        }
        // The same with a callee known to touch only esp (Lifter::set_touched):
        // the x87 stack and the control word stay in locals over the call.
        const std::unordered_map<uint32_t, uint32_t> only_esp{{0x11370u, 1u << 4}};
        Lifter knowing(dec);
        knowing.set_touched(&only_esp);
        r = knowing.lift(over);
        CHECK(r.has_value());
        if (r) {
            CHECK(r->contains("rt::st32(m, esp, 0x12087u, 0x12082u); c.esp = esp; fn_00011370(c); esp = c.esp; "
                              "rt::check_return(c, 0x12087u, 0x12082u);"));
            CHECK(r->contains("fr0 = rt::fadd<2u>(fpcw, fr0, fr7);"));  // the depth carries over the call, fld1's value narrow
            CHECK(r->contains("c.esp = esp; c.st[(fb + 0u) & 7u] = fr0; c.st[(fb + 7u) & 7u] = fr7; c.ftop = fb; c.ftag = rtag; return;"));
        }
        // The callee as a small leaf run inline (Lifter::set_inline): its
        // registers are the caller's, by reference, so esp is neither stored
        // nor loaded; the x87 state still goes through the Context.
        if (f.contains(0x11370)) {
            const Function& leaf = f.at(0x11370);
            Lifter::Refs lr;
            // x87 leaves aren't chosen (Lifter::inlinable), but run inline all the same.
            CHECK(lifter.lift(leaf, &lr).has_value() && !Lifter::inlinable(leaf, lr, nullptr));
            const std::unordered_map<uint32_t, uint32_t> leaf_touches{{0x11370u, lr.regs}};
            Lifter inliner(dec);
            inliner.set_touched(&leaf_touches);
            auto li = inliner.lift_inline(leaf);
            CHECK(li.has_value());
            if (li) {
                CHECK(li->regs == ((1u << 4) | (1u << 18)) && li->written == (1u << 4));  // esp, and the control word read
                CHECK(li->text.starts_with("QILIN_HOT static void il_00011370([[maybe_unused]] rt::Context& c, [[maybe_unused]] const rt::Mem& m, "
                                           "uint32_t& back_, [[maybe_unused]] uint32_t& esp, uint32_t& fpcw) {\n    QILIN_FRAME(0x11370u, esp);\n"
                                           "    [[maybe_unused]] uint32_t fb = c.ftop;\n"));
                CHECK(!li->text.contains("c.esp") && !li->text.contains("c.ret_to") && !li->text.contains("c.fpcw"));
                CHECK(li->text.contains("back_ = rt::ld32(m, esp, 0x11384u); esp += 4u; c.st[(fb + 6u) & 7u] = fr6; "
                                        "c.st[(fb + 7u) & 7u] = fr7; c.ftop = (fb - 1u) & 7u; c.ftag = rt::tag_rotl(rtag, 1u); return;"));
                const std::unordered_map<uint32_t, Lifter::Inline> inl{{0x11370u, *li}};
                inliner.set_inline(&inl);
                Lifter::Refs used;
                r = inliner.lift(over, &used);
                CHECK(r.has_value() && used.inlined == std::vector<uint32_t>{0x11370u});
                // esp and fpcw neither stored nor loaded; the x87 stack as at any call.
                CHECK(r && r->contains("{ esp -= 4u; rt::st32(m, esp, 0x12087u, 0x12082u); c.st[(fb + 7u) & 7u] = fr7; "
                                       "c.ftop = (fb - 1u) & 7u; c.ftag = rt::tag_rotl(rtag, 1u); "
                                       "uint32_t back_ = 0u; il_00011370(c, m, back_, esp, fpcw); fb = c.ftop; rtag = c.ftag; "
                                       "fr0 = c.st[(fb + 0u) & 7u]; fr1 = c.st[(fb + 1u) & 7u]; rt::check_return(back_, 0x12087u, 0x12082u); }"));
                CHECK(r && r->contains("    uint32_t fpcw = c.fpcw;\n"));  // read by the leaf before anything writes it
            }
        }
    }
    {
        Function fu;
        fu.start = 0x12100;
        fu.insns = {0x12100, 0x12102, 0x12104, 0x12106, 0x12108, 0x1210B, 0x1210D, 0x1210F, 0x12110, 0x12113, 0x12115, 0x12116};
        auto r = lifter.lift(fu);
        CHECK(r.has_value());
        if (r) {
            CHECK(r->contains("bool k_be = false, k_l = false, k_le = false, k_nle = false;"));
            CHECK(r->contains("k_l = int8_t(a) < int8_t(b);") && r->contains("k_nle = int8_t(a) > int8_t(b);"));  // cmp al, cl
            CHECK(r->contains("if (k_l) { goto L_00012108; }"));
            CHECK(r->contains("k_be = r == 0u;") && r->contains("k_nle = int32_t(r) > 0;"));  // test eax, eax
            CHECK(r->contains("k_le = int32_t(r) <= 0;") && r->contains("if (k_le) { goto L_0001210D; }"));
            CHECK(r->contains("rt::set_lo8(edx, uint32_t(k_nle));"));
            CHECK(r->contains("k_be = a <= b;") && r->contains("if (k_be) { goto L_00012110; }"));  // cmp eax, ecx; jbe
            CHECK(r->contains("cf = a < b;") && r->contains("cf = false;"));  // adc's carry in, from either
            CHECK(r->contains("if (sf != of) {"));  // after adc: not fused
        }
    }
    {
        // Lifter::close: a function's registers with its callees', transitively;
        // a callee with no lifted body, or one calling through dispatch: all.
        std::unordered_map<uint32_t, Lifter::Refs> refs;
        refs[1].regs = 0x10u;
        refs[1].callees = {2u};
        refs[2].regs = 0x01u;
        refs[2].callees = {1u};  // recursion
        refs[3].regs = 0x01u;
        refs[3].callees = {4u};  // no lifted body
        refs[5].regs = 0x01u;
        refs[5].opaque = true;
        refs[6].regs = 0x02u;
        refs[6].callees = {5u};
        auto t = Lifter::close(refs);
        CHECK(t[1] == 0x11u && t[2] == 0x11u);
        CHECK(t[3] == Lifter::kAllRegs && t[5] == Lifter::kAllRegs && t[6] == Lifter::kAllRegs);
    }
    {
        Function ro;
        ro.start = 0x120E0;
        ro.insns = {0x120E0, 0x120E6, 0x120EC, 0x120F2};
        auto r = lifter.lift(ro);
        CHECK(r.has_value());
        if (r) {
            CHECK(r->contains("rt::fld32(0x3F800000u)"));
            CHECK(r->contains("rt::f64_raw(0x400000003F800000ull)"));
            CHECK(r->contains("rt::fld32(rt::ld32(m, uint32_t(0x12000u), 0x120ECu))"));  // the thunk table is loaded
        }
    }
    {
        Function bits;
        bits.start = 0x120C0;
        bits.insns = {0x120C0, 0x120C4, 0x120C8, 0x120CE, 0x120D1, 0x120D4, 0x120D6, 0x120D7};
        auto r = lifter.lift(bits);
        CHECK(r.has_value());
        if (r) {
            // A register offset picks the dword (signed, high bits); an immediate one is modulo 32.
            CHECK(r->contains("const uint32_t a_ = uint32_t(uint32_t(esp) + uint32_t(int32_t(o_) >> 5) * 4u);"));
            CHECK(r->contains("rt::st32(m, a_, (v_ | b_), 0x120C0u);"));
            CHECK(r->contains("const uint32_t o_ = 5u;") && r->contains("const uint32_t a_ = uint32_t(esp + 0x4u);"));
            CHECK(r->contains("eax = (v_ & ~b_);") && r->contains("eax = (v_ ^ b_);"));
            CHECK(r->contains("cf = (v_ & b_) != 0;"));  // btc's CF is read by the jb
        }
    }
    if (f.contains(0x11340)) {
        auto r = lifter.lift(f.at(0x11340));  // negative cases: unsigned values of ecx
        CHECK(r.has_value() && r->contains("case 4294967292u: goto L_00011353;") &&
              r->contains("case 4294967295u: goto L_0001135C;"));
    }
    if (f.contains(0x112A0)) {
        auto r = lifter.lift(f.at(0x112A0));  // the label is lifted as part of its function
        CHECK(r.has_value() && r->contains("L_000112B0"));
    }
    if (f.contains(0x11010)) {
        auto r = lifter.lift(f.at(0x11010));
        CHECK(r.has_value());
        if (r) {
            CHECK(r->contains("switch (eax)"));
            CHECK(r->contains("case 2u: goto L_00011026;"));
            // cmp eax, 2 feeds only ja: the condition is computed from the
            // operands (plan_fusion), and none of the flags.
            CHECK(r->contains("k_nbe = a > b;") && r->contains("if (k_nbe) {"));
            CHECK(r->contains("bool k_nbe = false;"));
            CHECK(!r->contains("cf = a < b;") && !r->contains("zf = r == 0;") && !r->contains("of = (("));
            // Only the registers it modifies are stored back.
            CHECK(r->contains("c.eax = eax;") && r->contains("c.esp = esp;"));
            CHECK(!r->contains("c.ebx = ebx;") && !r->contains("c.xmm[0] = xmm0;"));
        }
    }
    if (f.contains(0x11100)) {
        auto r = lifter.lift(f.at(0x11100));
        CHECK(r.has_value() && r->contains("switch (ecx)"));
    }
    if (f.contains(0x11000)) {
        // Calls: push the guest return address, store what was written since
        // the last call, call, load what is read next, check the return.
        auto r = lifter.lift(f.at(0x11000));
        CHECK(r.has_value());
        if (r) {
            CHECK(r->contains("esp -= 4u; rt::st32(m, esp, 0x11005u, 0x11000u); c.esp = esp; fn_00011010(c); esp = c.esp; "
                              "rt::check_return(c, 0x11005u, 0x11000u); }"));
            CHECK(r->contains("fn_00011100(c);") && r->contains("fn_00011130(c);"));
            CHECK(!r->contains("esp0_"));
        }
        // A callee that can return past its caller (Conventions::returns_past_caller).
        Conventions conv;
        conv.returns_past_caller = {0x11010u};
        Lifter with(dec, &conv);
        auto p = with.lift(f.at(0x11000));
        CHECK(p.has_value());
        if (p) {
            CHECK(p->contains("const uint32_t esp0_ = c.esp;"));
            CHECK(p->contains("fn_00011010(c); if (c.ret_to != 0x11005u && c.esp == esp0_ + 4u) { return; } esp = c.esp; "
                              "rt::check_return(c, 0x11005u, 0x11000u); }"));
            CHECK(p->contains("fn_00011100(c); esp = c.esp; rt::check_return("));  // the other calls as before
        }
        // Native code before and after a function (Conventions::before_entry, after_return).
        Conventions hooks;
        hooks.before_entry = {0x11000u};
        hooks.after_return = {0x11000u};
        Lifter hooked(dec, &hooks);
        auto h = hooked.lift(f.at(0x11000));
        CHECK(h.has_value());
        if (h) {
            CHECK(h->contains("    QILIN_FRAME(0x11000u, c.esp);\n    rt::before_entry(c, 0x11000u);\n"));
            CHECK(h->contains("c.esp = esp; rt::after_return(c, 0x11000u); return;"));
        }
        // Native code that may do the whole function (Conventions::instead).
        Conventions whole;
        whole.before_entry = whole.instead = {0x11000u};
        Lifter asked(dec, &whole);
        auto w = asked.lift(f.at(0x11000));
        CHECK(w.has_value());
        if (w) {
            CHECK(w->contains("    QILIN_FRAME(0x11000u, c.esp);\n    if (rt::instead_of(c, 0x11000u)) return;\n"));
            CHECK(!w->contains("rt::before_entry(") && !w->contains("rt::after_return("));
        }
    }
    {
        // A small leaf run inline (Lifter::set_inline) at a call, a tail
        // call and a conditional tail call: its registers are the caller's.
        Function leaf, tails, calls;
        leaf.start = 0x12120;
        leaf.insns = {0x12120, 0x12123, 0x12124};
        tails.start = 0x12130;
        tails.insns = {0x12130, 0x12132, 0x12134, 0x12136};
        calls.start = 0x12140;
        calls.insns = {0x12140, 0x12145, 0x12147};
        Lifter::Refs lr;
        CHECK(lifter.lift(leaf, &lr).has_value() && Lifter::inlinable(leaf, lr, nullptr));
        Conventions hooks;
        hooks.after_return = {0x12120u};
        CHECK(!Lifter::inlinable(leaf, lr, &hooks) && !Lifter::inlinable(leaf, lr, nullptr, 2));
        Conventions glue;
        glue.stack_glue.insert(0x12120u);
        CHECK(!Lifter::inlinable(leaf, lr, &glue));
        const std::unordered_map<uint32_t, uint32_t> touches{{0x12120u, lr.regs}};
        Lifter inliner(dec);
        inliner.set_touched(&touches);
        auto li = inliner.lift_inline(leaf);
        CHECK(li.has_value() && li->regs == 0x13u && li->written == 0x11u);  // eax, ecx, esp; eax and esp written
        if (li) {
            CHECK(li->text.contains("back_ = rt::ld32(m, esp, 0x12124u); esp += 4u; return;\n"));
            const std::unordered_map<uint32_t, Lifter::Inline> inl{{0x12120u, *li}};
            inliner.set_inline(&inl);
            auto r = inliner.lift(tails);
            CHECK(r.has_value());
            if (r) {
                // Returning as the leaf's ret would: its return address, then
                // the registers it and we wrote (ecx: only on the second path).
                CHECK(r->contains("if (zf) { QILIN_TAIL(); uint32_t back_ = 0u; il_00012120(c, m, back_, eax, ecx, esp); "
                                  "c.ret_to = back_; c.eax = eax; c.esp = esp; return; }  // conditional tail call"));
                CHECK(r->contains("{ QILIN_TAIL(); uint32_t back_ = 0u; il_00012120(c, m, back_, eax, ecx, esp); "
                                  "c.ret_to = back_; c.eax = eax; c.ecx = ecx; c.esp = esp; return; }  // tail call"));
                CHECK(!r->contains("fn_00012120"));
            }
            r = inliner.lift(calls);
            CHECK(r.has_value());
            if (r) {
                // Nothing stored or loaded around it: the return address is checked as it comes back.
                CHECK(r->contains("{ esp -= 4u; rt::st32(m, esp, 0x12145u, 0x12140u); uint32_t back_ = 0u; "
                                  "il_00012120(c, m, back_, eax, ecx, esp); rt::check_return(back_, 0x12145u, 0x12140u); }"));
                CHECK(r->contains("c.ret_to = rt::ld32(m, esp, 0x12147u); esp += 4u; c.eax = eax; c.esp = esp; return;"));
            }
        }
        // What a call adds to esp (Lifter::stack_pops): proven through push,
        // pop and constant adjustments, and through callees already proven.
        Lifter walker(dec);
        walker.set_touched(&touches);
        const std::unordered_map<uint32_t, uint32_t> none, leaf4{{0x12120u, 4u}};
        CHECK(walker.stack_pops(leaf, none) == 4u);
        CHECK(!walker.stack_pops(calls, none) && walker.stack_pops(calls, leaf4) == 4u);
        CHECK(!walker.stack_pops(tails, none) && walker.stack_pops(tails, leaf4) == 4u);  // tail calls return as their target
        if (f.contains(0x11390)) CHECK(walker.stack_pops(f.at(0x11390), none) == 4u);  // push, push, push, add esp, 0xC
        if (f.contains(0x11370)) CHECK(walker.stack_pops(f.at(0x11370), none) == 4u);
        Conventions past;
        past.returns_past_caller = {0x12120u};
        Lifter wary(dec, &past);
        wary.set_touched(&touches);
        CHECK(!wary.stack_pops(calls, leaf4) && !wary.stack_pops(leaf, none));  // a call that may return past us
        // Round by round: the caller once its callee is proven.
        CHECK(walker.stack_effects({leaf, calls, tails}) ==
              (std::unordered_map<uint32_t, uint32_t>{{0x12120u, 4u}, {0x12130u, 4u}, {0x12140u, 4u}}));
        // Called (not inline), esp after the call is ours plus that, not the Context's.
        walker.set_stack(&leaf4);
        auto r = walker.lift(calls);
        CHECK(r.has_value() && r->contains("0x12140u); c.esp = esp; fn_00012120(c); eax = c.eax; esp = uint32_t(esp + 4u); "
                                           "rt::check_return(c, 0x12145u, 0x12140u);"));
        r = lifter.lift(calls);
        CHECK(r.has_value() && r->contains("esp = c.esp;") && !r->contains("esp = uint32_t(esp +"));
    }
    if (f.contains(0x112D0)) {
        auto r = lifter.lift(f.at(0x112D0));  // __ehhandler stub: mov eax, &FuncInfo; jmp __CxxFrameHandler
        CHECK(r.has_value() && r->contains("eax = 0x12040u;") && r->contains("{ QILIN_TAIL(); c.eax = eax; fn_00011130(c); return; }  // tail call"));
    }
    if (f.contains(0x11130)) {
        auto r = lifter.lift(f.at(0x11130));
        CHECK(!r && r.error().kind == LiftFailure::Kind::Fragment && r.error().detail.contains("return address"));
    }

    // ---------------------------------------------------------------- runtime helpers
    // fsin, fcos, fsincos, fptan: out of range is a finite |x| >= 2^63; a NaN or an infinity is in range
    // (an invalid operation: NaN results, written and pushed).
    CHECK(rt::x87_trig_in_range(1.0) && rt::x87_trig_in_range(-0x1.fffffffffffffp62) && !rt::x87_trig_in_range(0x1p63) &&
          !rt::x87_trig_in_range(-0x1p100) && !rt::x87_trig_in_range(0x1.fffffffffffffp1023));
    CHECK(rt::x87_trig_in_range(rt::dfrom(0x7FF8000000000000ull)) && rt::x87_trig_in_range(rt::dfrom(0xFFF0000000000000ull)) &&
          rt::x87_trig_in_range(rt::dfrom(0x7FF0000000000000ull)));
    CHECK(rt::fsin(rt::dfrom(0x7FF0000000000000ull)) != rt::fsin(rt::dfrom(0x7FF0000000000000ull)));  // NaN
    CHECK(rt::parity8(0) && !rt::parity8(1) && rt::parity8(3) && rt::parity8(0x100));
    CHECK(rt::cvtt_f32_i32(-1.9f) == uint32_t(-1));
    CHECK(rt::cvtt_f32_i32(std::numeric_limits<float>::quiet_NaN()) == 0x80000000u);
    CHECK(rt::cvtt_f32_i32(3e9f) == 0x80000000u);
    CHECK(rt::cvtt_f32_i32(-2147483648.0f) == 0x80000000u);  // exactly INT_MIN: representable
    CHECK(rt::cvt_f32_i32(2.5f) == 2 && rt::cvt_f32_i32(3.5f) == 4);  // round half to even
    {
        const uint32_t one = rt::u32(1.0f), nan = 0x7FC00000u, pz = 0, nz = 0x80000000u;
        CHECK(rt::cmpss<0>(pz, nz) == UINT32_MAX && rt::cmpss<1>(pz, one) == UINT32_MAX &&
              rt::cmpss<2>(pz, nz) == UINT32_MAX && rt::cmpss<3>(nan, one) == UINT32_MAX);
        CHECK(rt::cmpss<4>(one, nan) == UINT32_MAX && rt::cmpss<5>(nan, one) == UINT32_MAX &&
              rt::cmpss<6>(one, nan) == UINT32_MAX && rt::cmpss<7>(nan, nan) == 0);
        const rt::Xmm comparison = rt::cmpps<0>(rt::Xmm{{one, nan, pz, one}}, rt::Xmm{{one, nan, nz, pz}});
        CHECK(rt::movmskps(comparison) == 5u);
        CHECK(rt::minss(nan, one) == one && rt::minss(one, nan) == nan);  // second operand on NaN
        CHECK(rt::minss(pz, nz) == nz && rt::maxss(nz, pz) == pz);        // second operand on ±0
    }
    {
        // The scalar operations: a NaN operand comes out quietened, the first
        // before the second, and an invalid operation gives the CPU's default
        // NaN; minss and maxss hand the operand's bits on, signalling or not.
        const uint32_t nans[] = {0x7F800001u, 0xFFA00005u, 0x7FC00000u, 0xFFC12345u, 0x7FFFFFFFu}, inf = 0x7F800000u, one = rt::u32(1.0f);
        using Scalar = uint32_t (*)(uint32_t, uint32_t);
        for (const uint32_t n : nans) {
            for (const Scalar op : {Scalar(rt::addss), Scalar(rt::subss), Scalar(rt::mulss), Scalar(rt::divss)}) {
                CHECK(op(n, one) == (n | 0x400000u) && op(one, n) == (n | 0x400000u) && op(n, inf) == (n | 0x400000u));
                for (const uint32_t o : nans) CHECK(op(n, o) == (n | 0x400000u));
            }
            CHECK(rt::sqrtss(n) == (n | 0x400000u));
            CHECK(rt::minss(one, n) == n && rt::maxss(one, n) == n && rt::minss(n, one) == one && rt::maxss(n, one) == one);
        }
        CHECK(rt::subss(inf, inf) == 0xFFC00000u && rt::addss(inf, inf | 0x80000000u) == 0xFFC00000u && rt::mulss(0, inf) == 0xFFC00000u &&
              rt::divss(0, 0) == 0xFFC00000u && rt::sqrtss(0xBF800000u) == 0xFFC00000u && rt::sqrtss(0x80000000u) == 0x80000000u);
        const rt::Xmm p{{10, 11, 12, 13}}, q{{20, 21, 22, 23}};
        auto is = [](const rt::Xmm& r, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
            return r.u[0] == a && r.u[1] == b && r.u[2] == c && r.u[3] == d;
        };
        CHECK(is(rt::shufps<0x00u>(p, q), 10, 10, 20, 20) && is(rt::shufps<0xE4u>(p, q), 10, 11, 22, 23) &&
              is(rt::shufps<0x1Bu>(p, q), 13, 12, 21, 20) && is(rt::shufps<0xC9u>(p, p), 11, 12, 10, 13));
        rt::Xmm own = p;
        own = rt::shufps<0x4Eu>(own, own);  // the destination as both operands
        CHECK(is(own, 12, 13, 10, 11));
    }
    {
        // The packed operations (the host's own vector instruction on x86-64)
        // give each lane's bits as the scalar operation does, NaNs, zeros,
        // infinities and denormals included.
        const uint32_t special[] = {0, 0x80000000u, 0x3F800000u, 0xBF800000u, 0x7F800000u, 0xFF800000u, 0x7FC00000u, 0xFFC00000u,
                                    0x7F800001u, 0xFFA00005u, 0x00000001u, 0x807FFFFFu, 0x7F7FFFFFu, 0x40490FDBu};
        uint64_t seed = 0x9E3779B97F4A7C15ull;
        auto next = [&] {
            seed ^= seed << 13, seed ^= seed >> 7, seed ^= seed << 17;
            return (seed & 3) == 0 ? special[(seed >> 8) % std::size(special)] : uint32_t(seed >> 32);
        };
        using Packed = rt::Xmm (*)(const rt::Xmm&, const rt::Xmm&);
        using Scalar = uint32_t (*)(uint32_t, uint32_t);
        const std::pair<Packed, Scalar> ops[] = {{rt::addps, rt::addss}, {rt::subps, rt::subss}, {rt::mulps, rt::mulss},
                                                 {rt::divps, rt::divss}, {rt::minps, rt::minss}, {rt::maxps, rt::maxss}};
        bool same = true;
        for (int round = 0; round < 200000 && same; ++round) {
            const rt::Xmm a{{next(), next(), next(), next()}}, b{{next(), next(), next(), next()}};
            for (const auto& [packed, scalar] : ops) {
                const rt::Xmm r = packed(a, b);
                for (int k = 0; k < 4; ++k) same = same && r.u[k] == scalar(a.u[k], b.u[k]);
            }
        }
        CHECK(same);
    }
    {
        std::vector<uint8_t> mem(64, 0);
        const rt::Mem m{mem.data(), mem.size()};
        for (int k = 0; k < 8; ++k) mem[size_t(k)] = uint8_t(k + 1);
        // Overlapping forward copy (dst = src + 1) replicates the first byte, like the CPU.
        uint32_t esi = 0, edi = 1, ecx = 6;
        rt::rep_movs(m, esi, edi, ecx, 1, 0);
        CHECK(mem[1] == 1 && mem[6] == 1 && mem[7] == 8 && esi == 6 && edi == 7 && ecx == 0);
        // A dword can overlap its own source when advancing by one byte.
        for (int k = 0; k < 9; ++k) mem[size_t(k)] = uint8_t(k + 1);
        esi = 0, edi = 1, ecx = 2;
        rt::rep_movs(m, esi, edi, ecx, 4, 0);
        constexpr uint8_t forward[] = {1, 1, 2, 3, 4, 4, 6, 7, 8};
        CHECK(std::equal(std::begin(forward), std::end(forward), mem.begin()));
        for (int k = 0; k < 9; ++k) mem[size_t(k)] = uint8_t(k + 1);
        esi = 5, edi = 4, ecx = 2;
        rt::rep_movs_back(m, esi, edi, ecx, 4, 0);
        constexpr uint8_t backward[] = {2, 3, 4, 6, 6, 7, 8, 9, 9};
        CHECK(std::equal(std::begin(backward), std::end(backward), mem.begin()));
        // Non-overlapping dword copy.
        esi = 0, edi = 32, ecx = 2;
        rt::rep_movs(m, esi, edi, ecx, 4, 0);
        CHECK(std::memcmp(&mem[32], &mem[0], 8) == 0 && edi == 40);
        // Non-uniform dword fill.
        edi = 16, ecx = 3;
        rt::rep_stos32(m, edi, ecx, 0x11223344u, 0);
        uint32_t v;
        std::memcpy(&v, &mem[24], 4);
        CHECK(v == 0x11223344u && edi == 28 && ecx == 0);
        edi = 24, ecx = 3;
        rt::rep_stos_back(m, edi, ecx, 0xA1B2C3D4u, 4, 0);
        CHECK(rt::ld32(m, 16, 0) == 0xA1B2C3D4u && rt::ld32(m, 24, 0) == 0xA1B2C3D4u && edi == 12 && ecx == 0);
    }
    // Forward repne scasb and repe cmpsb in page-bounded native batches:
    // the guest's cursor, count and last operands as the byte loop leaves them.
    {
        std::vector<uint8_t> mem(0x4000, 0xAB);
        const rt::Mem m{mem.data(), mem.size()};
        uint32_t edi = 0xFE8, ecx = 0xFFFFFFFFu;
        mem[0x1031] = 0;
        CHECK(rt::rep_scan8(m, edi, ecx, 0, 0) == 0);
        CHECK(edi == 0x1032 && ecx == 0xFFFFFFFFu - 0x4Au);
        edi = 0xFE8, ecx = 73;
        mem[0x1030] = 0xCE;
        CHECK(rt::rep_scan8(m, edi, ecx, 1, 0) == 0xCE && edi == 0x1031 && ecx == 0);
        CHECK(rt::rep_scan8(m, edi, ecx, 1, 0) == 0 && edi == 0x1031 && ecx == 0);

        uint32_t esi = 0xFE8, a = 0, b = 0;
        edi = 0x1FF8, ecx = 100;
        rt::rep_compare8(m, esi, edi, ecx, a, b, 0);
        CHECK(esi == 0x1031 && edi == 0x2041 && ecx == 27 && a == 0xCE && b == 0xAB);
        esi = 0x2001, edi = 0x3003, ecx = 64;
        rt::rep_compare8(m, esi, edi, ecx, a, b, 0);
        CHECK(esi == 0x2041 && edi == 0x3043 && ecx == 0 && a == 0xAB && b == 0xAB);
        a = 1, b = 2;
        rt::rep_compare8(m, esi, edi, ecx, a, b, 0);
        CHECK(esi == 0x2041 && edi == 0x3043 && ecx == 0 && a == 1 && b == 2);
    }

    // ---------------------------------------------------------------- identify
    // The launcher's contract (identify.hpp): the supported build, another
    // game, another release, an incomplete or unreadable folder.
    {
        namespace fs = std::filesystem;
        auto with = [](uint32_t title_id, uint32_t timestamp, uint32_t region) {
            auto d = make_xbe();
            put32(d, 0x114, timestamp);
            put32(d, 0x408, title_id);
            put32(d, 0x4A0, region);  // the certificate's game region
            return d;
        };
        const auto right = with(kGhoulies.title_id, kGhoulies.timestamp, 1);
        // The releases as build.hpp describes them, with this test's
        // executable as the pinned USA build.
        const std::string right_sha = sha256_hex(right);
        const game::BuildDescription releases[] = {
            {"USA", "Grabbed by the Ghoulies (USA)", kGhoulies.title_id, 1, kGhoulies.timestamp, right_sha},
            {"Europe", "Grabbed by the Ghoulies (Europe)", kGhoulies.title_id, 4, 0, {}},
            {"Japan", "Grabbed by the Ghoulies (Japan)", kGhoulies.title_id, 2, 0, {}},
        };
        auto id_xbe = [&](std::span<const uint8_t> xbe, std::string_view missing) { return identify_xbe(xbe, missing, kGhoulies, {}, releases); };
        auto id = [&](const fs::path& input, std::string_view want = {}, bool image = false) {
            return identify(input, want, kGhoulies, image, releases);
        };
        Identity i = id_xbe(right, "");
        CHECK(i.code == 0 && i.ok && i.title == "Grabbed by the Ghoulies (USA)" && i.id == "MS-083" && i.version == "0");
        CHECK(i.build == "USA" && i.checked);
        CHECK(i.message == "This is Grabbed by the Ghoulies (USA), MS-083 (built 24 September 2003): the right disc.");

        i = id_xbe(with(0x4D530004u, kGhoulies.timestamp, 1), "");
        CHECK(i.code == 3 && !i.ok && i.id == "MS-004" && i.title == "T\xF0\x9F\x98\x80 (USA)");
        CHECK(i.message.contains("(USA, MS-004, version 0), not Grabbed by the Ghoulies.") &&
              i.message.ends_with("This download is for Grabbed by the Ghoulies (USA), MS-083 (built 24 September 2003)."));

        // Another release, by its certificate: unchecked, named with its
        // hash, timestamp, title ID and regions, and not built yet (the
        // runtime still holds USA-only addresses: game.hpp's kRuntimePinned).
        {
            const auto europe = with(kGhoulies.title_id, kGhoulies.timestamp + 20 * 86400, 4);
            i = id_xbe(europe, "");
            CHECK(!game::kRuntimePinned.empty());
            CHECK(i.code == 3 && !i.ok && i.id == "MS-083" && i.title == "Grabbed by the Ghoulies (Europe)" && i.build == "Europe" && !i.checked);
            CHECK(i.message.starts_with("This is Grabbed by the Ghoulies (Europe), MS-083 version 0: a release this port knows by its certificate (SHA-256 " +
                                        sha256_hex(europe) + ", timestamp 1066154049 (built 14 October 2003), title ID 4D530053, regions 4 (Europe)), "
                                        "but has only been checked against the USA release. It can't be built yet"));
            CHECK(i.message.ends_with("This download is for Grabbed by the Ghoulies (USA), MS-083 (built 24 September 2003)."));
            i = id_xbe(with(kGhoulies.title_id, 1083196800u, 2), "");
            CHECK(i.code == 3 && i.build == "Japan" && i.title == "Grabbed by the Ghoulies (Japan)" && i.message.contains("regions 2 (Japan)"));
            // The USA certificate on other bytes: changed or damaged, refused.
            auto changed = right;
            changed.push_back(0x90);
            i = id_xbe(changed, "");
            CHECK(i.code == 3 && !i.ok && i.build == "USA" && !i.checked);
            CHECK(i.message == "This is Grabbed by the Ghoulies (USA) by its certificate, but its default.xbe isn't the one this port was checked "
                               "against: its SHA-256 is " + sha256_hex(changed) + ", not " + right_sha +
                               ". It has been changed (patched) or damaged: extract it from your disc again. This download is for Grabbed by "
                               "the Ghoulies (USA), MS-083 (built 24 September 2003).");
            // The USA region with another timestamp: no release described.
            i = id_xbe(with(kGhoulies.title_id, kGhoulies.timestamp + 86400, 1), "");
            CHECK(i.code == 3 && i.build.empty() && i.message.starts_with("This is Grabbed by the Ghoulies (USA, MS-083), but a release this port "
                                                                          "doesn't know: its default.xbe was built 25 September 2003"));
            // The real build.hpp: this test's executable isn't the pinned one.
            CHECK(identify_xbe(right, "").message.contains("changed (patched) or damaged"));
        }

        i = id_xbe(right, "bundles");
        CHECK(i.code == 2 && !i.ok && i.title == "Grabbed by the Ghoulies (USA)" && i.message.contains("no bundles folder"));
        CHECK(id_xbe(std::vector<uint8_t>{9, 0}, "").code == 2);
        CHECK(xbe_date(0) == "1 January 1970" && xbe_date(951782400) == "29 February 2000" && xbe_date(kGhoulies.timestamp) == "24 September 2003");

        // On a folder, as the launcher runs it (a Unicode name, any case).
        const fs::path dir = qilin::test::temp_place(fs::path(u8"ghoulies-identify-\u4fdd\u5b58"));
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir / "Bundles");
        fs::create_directories(dir / "xwavebank");
        auto put = [](const fs::path& path, std::span<const uint8_t> bytes) {
            std::ofstream output(path, std::ios::binary);
            output.write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
        };
        put(dir / "default.xbe", right);
        i = id(dir);
        CHECK(i.code == 2 && i.message.contains("no demand folder"));
        fs::create_directories(dir / "DEMAND");
        CHECK(id(dir).code == 0);
        CHECK(id(dir, "Grabbed by the Ghoulies (USA)").code == 0);
        CHECK(id(dir, "Grabbed by the Ghoulies").code == 0);
        CHECK(id(dir / "default.xbe").code == 0);
        CHECK(id(dir, "Grabbed by the Ghoulies (Europe)").code == 2);
        CHECK(id(dir / "missing").code == 2);
        i = id(dir / "Bundles");
        CHECK(i.code == 2 && i.message.starts_with("There's no default.xbe in this folder."));
        // default.xbe by another case, as some extractors write it (told
        // apart on Linux and macOS's case-sensitive volumes).
        {
            const fs::path other = dir / "any-case";
            fs::create_directories(other / "bundles");
            fs::create_directories(other / "demand");
            fs::create_directories(other / "xwavebank");
            put(other / "Default.XBE", right);
            CHECK(id(other).code == 0);
            CHECK(Xbe::load(utf8_path(other / "default.xbe")).has_value());
            CHECK(!Xbe::load(utf8_path(other / "missing.xbe")).has_value());
        }
        const uint8_t two[] = {9, 0};
        put(dir / "game.iso", two);
        i = id(dir / "game.iso");
        CHECK(i.code == 2 && i.message.starts_with("This is a file, not a folder."));
        // A disc image of another game, chosen itself or in the folder
        // chosen: named from its default.xbe, as an image. The right one:
        // told to be extracted, or with --allow-disc-image taken (its
        // folders there).
        {
            const auto other_game = with(0x4D530004u, kGhoulies.timestamp, 1);
            const fs::path others = dir / "others";
            fs::create_directories(others);
            put(others / "Other.iso", make_disc_with(other_game, {"bundles", "demand", "xwavebank"}));
            i = id(others / "Other.iso");
            CHECK(i.code == 3 && !i.ok && i.id == "MS-004" &&
                  i.message.starts_with("This Xbox disc image is T\xF0\x9F\x98\x80 (USA, MS-004, version 0), not Grabbed by the Ghoulies."));
            CHECK(id(others / "Other.iso", {}, true).code == 3);
            i = id(others);
            CHECK(i.code == 3 && i.message.starts_with("This folder holds the disc image Other.iso, not the extracted disc. This Xbox disc image is T"));
            const fs::path mine = dir / "mine";
            fs::create_directories(mine);
            put(mine / "Ghoulies.iso", make_disc_with(right, {"Bundles", "Demand", "XWaveBank"}));
            i = id(mine / "Ghoulies.iso");
            CHECK(i.code == 2 && i.id == "MS-083" && i.message.starts_with("This is the disc image of Grabbed by the Ghoulies (USA), the right disc"));
            i = id(mine);
            CHECK(i.code == 2 && i.message.contains("It is Grabbed by the Ghoulies (USA), the right disc.") && i.message.contains("extract-xiso"));
            // Where the image itself may be chosen (the Windows launcher),
            // the folder holding it says to choose it, not to extract it.
            i = id(mine, {}, true);
            CHECK(i.code == 2 && i.message.ends_with("the right disc: choose the disc image Ghoulies.iso itself.") &&
                  !i.message.contains("extract-xiso"));
            // Several images: the right one is told of, whichever the
            // folder lists first (another game's, an unreadable one).
            {
                const fs::path several = dir / "several";
                fs::create_directories(several);
                put(several / "A Other.iso", make_disc_with(other_game, {"bundles", "demand", "xwavebank"}));
                put(several / "B Broken.iso", make_disc_with(std::vector<uint8_t>{9, 0}, {}));
                put(several / "C Ghoulies.iso", make_disc_with(right, {"bundles", "demand", "xwavebank"}));
                i = id(several);
                CHECK(i.code == 2 && i.id == "MS-083" &&
                      i.message.starts_with("This folder holds the disc image C Ghoulies.iso (and 2 other disc images), not the extracted disc. "
                                            "It is Grabbed by the Ghoulies (USA), the right disc."));
                fs::remove(several / "C Ghoulies.iso", ec);
                i = id(several);  // none of them this game: the readable one is named
                CHECK(i.code == 3 && i.message.starts_with("This folder holds the disc image A Other.iso (and 1 other disc image), not the "
                                                           "extracted disc. This Xbox disc image is T"));
                // Two extracted discs one folder down: both named.
                fs::remove_all(several, ec);
                fs::create_directories(several / "disc 2");
                fs::create_directories(several / "disc 1");
                put(several / "disc 1" / "default.xbe", right);
                put(several / "disc 2" / "default.xbe", right);
                i = id(several);
                CHECK(i.code == 2 && i.message.contains("the folders disc 1 and disc 2 inside it each have one"));
                fs::remove_all(several, ec);
            }
            i = id(mine / "Ghoulies.iso", "Grabbed by the Ghoulies (USA)", true);
            CHECK(i.code == 0 && i.ok && i.message.ends_with(": the right disc."));
            // An image whose default.xbe is damaged: said of the image (it
            // wasn't extracted, so being told to extract it again misleads).
            put(mine / "Broken.iso", make_disc_with(std::vector<uint8_t>{9, 0}, {"bundles", "demand", "xwavebank"}));
            i = id(mine / "Broken.iso", {}, true);
            CHECK(i.code == 2 && !i.ok && i.message.starts_with("This Xbox disc image's default.xbe isn't a readable Xbox program"));
            fs::remove(mine / "Broken.iso", ec);
            // One whose copy was cut short: its last file ends past the image.
            auto cut = make_disc_with(right, {"bundles", "demand", "xwavebank"});
            cut.resize(cut.size() - 2048);
            put(mine / "Cut.iso", cut);
            i = id(mine / "Cut.iso", {}, true);
            CHECK(i.code == 2 && !i.ok && i.message.contains("outside the image") && i.message.ends_with("make a new copy of your disc."));
            fs::remove(mine / "Cut.iso", ec);
            put(mine / "Part.iso", make_disc_with(right, {"bundles", "xwavebank"}));
            i = id(mine / "Part.iso", {}, true);
            CHECK(i.code == 2 && i.message.contains("no demand folder"));
            // Another game extracted: said to be the extracted disc.
            const fs::path other_dir = dir / "other-dir";
            fs::create_directories(other_dir / "bundles");
            fs::create_directories(other_dir / "demand");
            fs::create_directories(other_dir / "xwavebank");
            put(other_dir / "default.xbe", other_game);
            i = id(other_dir);
            CHECK(i.code == 3 && i.message.starts_with("This extracted disc is T\xF0\x9F\x98\x80 (USA, MS-004, version 0), not "));
        }
        put(dir / "default.xbe", two);
        CHECK(id(dir).code == 2);
        fs::remove_all(dir, ec);

#ifdef QILIN_EXE
        // The real qilin, started as the launcher starts it, on a folder
        // with a Japanese and an accented name: the name reaches it only
        // through its command line, which Windows gives a narrow main() in
        // the ANSI code page (command_line.hpp reads the UTF-16 one).
        {
            const fs::path unicode = qilin::test::temp_place(fs::path(u8"ghoulies-identify-保存 été"));
            fs::remove_all(unicode, ec);
            for (const char* sub : {"bundles", "demand", "xwavebank"}) fs::create_directories(unicode / sub);
            put(unicode / "default.xbe", right);
            const fs::path out = unicode / "identify.json";
            auto run_identify = [&](const fs::path& input) {
                fs::remove(out, ec);
#ifdef _WIN32
                const std::wstring line = L"\"\"" + qilin::native_path(QILIN_EXE).wstring() + L"\" identify \"" + input.wstring() +
                                          L"\" --json --build \"Grabbed by the Ghoulies (USA)\" > \"" + out.wstring() + L"\"\"";
                const int code = _wsystem(line.c_str());
#else
                const std::string line = std::string("'") + QILIN_EXE + "' identify '" + input.string() +
                                         "' --json --build 'Grabbed by the Ghoulies (USA)' > '" + out.string() + "'";
                const int status = std::system(line.c_str());
                const int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
                std::ifstream in(out, std::ios::binary);
                return std::pair{code, std::string(std::istreambuf_iterator<char>(in), {})};
            };
            auto [code, text] = run_identify(unicode);
            // (This test's default.xbe has the USA certificate but not its
            // bytes: refused as changed, which shows it was read.)
            CHECK(code == 3 && text.starts_with("{\"ok\": false, \"title\": \"T") && text.contains("\"build\": \"USA\", \"checked\": false") &&
                  text.contains("changed (patched) or damaged"));
            std::tie(code, text) = run_identify(unicode / "default.xbe");
            CHECK(code == 3 && text.contains("changed (patched) or damaged"));
            // A name it can't find comes back in the message as it was given.
            const std::u8string missing = u8"é保存-missing";
            std::tie(code, text) = run_identify(unicode / fs::path(missing));
            CHECK(code == 2 && text.starts_with("{\"ok\": false") && text.contains(std::string(missing.begin(), missing.end())));
            fs::remove_all(unicode, ec);
        }
#endif

        Identity quoted;
        quoted.message = "a \"b\"\n";
        CHECK(to_json(quoted) ==
              "{\"ok\": false, \"title\": \"\", \"id\": \"\", \"version\": \"\", \"build\": \"\", \"checked\": false, \"message\": \"a \\\"b\\\"\\n\"}\n");
    }

    // ---------------------------------------------------------------- fprem
    {
        auto rem = [](double a, double b, uint32_t* codes) {
            uint32_t sw = 0xFFFFu;
            const double r = rt::fprem(a, b, sw);
            *codes = sw & 0x4700u;
            CHECK((sw | 0x4700u) == 0xFFFFu);  // nothing else in the status word changes
            return r;
        };
        uint32_t codes_ = 0;
        // C0 (0x100) C3 (0x4000) C1 (0x200) = the truncated quotient's bits 2 1 0; C2 (0x400) clear.
        CHECK(rem(7.0, 2.0, &codes_) == 1.0 && codes_ == (0x4000u | 0x0200u));           // q = 3
        CHECK(rem(-7.0, 2.0, &codes_) == -1.0 && codes_ == (0x4000u | 0x0200u));         // the dividend's sign, |q| = 3
        CHECK(rem(5.5, 1.0, &codes_) == 0.5 && codes_ == (0x0100u | 0x0200u));           // q = 5
        CHECK(rem(1.0, 3.0, &codes_) == 1.0 && codes_ == 0u);                            // q = 0
        CHECK(rem(64.0, 8.0, &codes_) == 0.0 && codes_ == 0u);                           // q = 8: its low three bits are 0
        CHECK(rem(1e300, 3.0, &codes_) == std::fmod(1e300, 3.0) && !(codes_ & 0x0400u)); // reduced fully in one step
        CHECK(rem(6.0, 1.7976931348623157e308, &codes_) == 6.0 && codes_ == 0u);         // 8 * b overflows
        // The x87's NaNs, on every host: the indefinite, and an operand's own, quietened.
        CHECK(rt::dbits(rem(1.0, 0.0, &codes_)) == rt::kX87Indefinite && rt::dbits(rem(INFINITY, 3.0, &codes_)) == rt::kX87Indefinite);
        CHECK(rt::dbits(rem(1.0, rt::dfrom(0x7FF0000000000005ull), &codes_)) == 0x7FF8000000000005ull);
    }

    // ---------------------------------------------------------------- JSON
    {
        JsonWriter j;
        j.begin_object().kv("a", uint8_t(7)).kv("b", true).kv("s", std::string("x\"y")).key("n").null().end_object();
        // (kept out of CHECK: MSVC's preprocessor mangles raw strings when stringizing)
        const std::string expected = R"({"a":7,"b":true,"s":"x\"y","n":null})";
        CHECK(j.str() == expected);
    }
    {
        // Bytes that aren't UTF-8 (a debug path, a section's name, a file
        // name on Linux) come out as U+FFFD, each: the JSON still parses.
        JsonWriter j;
        j.value(std::string_view("a\xFF" "b\xC3\xA9" "\xC0\xAF" "\xF0\x9F\x98\x80" "\xED\xA0\x80" "\xE2\x82"));
        const std::string r = "\xEF\xBF\xBD";
        CHECK(j.str() == "\"a" + r + "b\xC3\xA9" + r + r + "\xF0\x9F\x98\x80" + r + r + r + r + r + "\"");
        Identity named;
        named.message = "Can't find /tmp/\xFF.";
        CHECK(to_json(named).contains("\"message\": \"Can't find /tmp/" + r + ".\"}"));
        // qilin info's JSON: a debug path in another code page, and a title
        // ID whose top bytes aren't letters (a NUL there once cut the string).
        auto bytes = make_xbe();
        put32(bytes, 0x408, 0x00000001);
        put32(bytes, 0x14C, kBase + 0x310);
        std::memcpy(&bytes[0x310], "D:\\\xFF.exe", 8);
        const auto other = Xbe::parse(bytes);
        CHECK(other.has_value());
        if (other) {
            const std::string json = other->to_json();
            CHECK(json.contains("\"title_id_str\": \"00000001\""));
            CHECK(json.contains("\"debug_path\": \"D:\\\\" + r + ".exe\""));
        }
        CHECK(x.to_json().contains("\"title_id_str\": \"MS-083\""));
    }

    // ---------------------------------------------------------------- game.hpp
    {
        // With nothing recorded about the build, the pass is told only what
        // the XBE says: all of .text is one lifted region, nothing is aligned.
        const CfgConfig g = game::cfg_config(x, false);
        CHECK(g.dataptr_lo == 0x11000 && g.dataptr_hi == 0x11400);
        CHECK(g.text_regions.size() == 1 && g.text_regions[0].lifted && g.text_regions[0].lo == 0x11000);
        CHECK(g.aligned_regions.empty());
        // The supported build's facts: regions in order, without gaps, the lifted and aligned ones among them.
        for (size_t k = 1; k < game::kTextRegions.size(); ++k) CHECK(game::kTextRegions[k].lo == game::kTextRegions[k - 1].hi);
        for (const game::Range& r : game::kLiftedRegions)
            CHECK(std::ranges::any_of(game::kTextRegions, [&](const TextRegion& t) { return t.lo == r.lo && t.hi == r.hi && t.lifted; }));
        for (const game::Range& r : game::kAlignedRegions)
            CHECK(std::ranges::any_of(game::kTextRegions, [&](const TextRegion& t) { return t.lo == r.lo && t.hi == r.hi; }));
        Decoder dec2(x);
        Cfg cfg2(x, dec2, g);
        cfg2.run();
        CHECK(cfg2.functions().contains(0x11000) && cfg2.functions().contains(0x11010));
        CHECK(game::kSha256.empty() || game::kSha256.size() == 64);
    }

    // ---------------------------------------------------------------- SHA-256
    {
        const std::string abc = "abc";
        CHECK(sha256_hex({reinterpret_cast<const uint8_t*>(abc.data()), abc.size()}) ==
              "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        CHECK(sha256_hex({}) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        const std::string two = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";  // two blocks
        CHECK(sha256_hex({reinterpret_cast<const uint8_t*>(two.data()), two.size()}) ==
              "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
        const std::vector<uint8_t> million(1000000, 'a');
        CHECK(sha256_hex(million) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
        CHECK(sha256(million) == sha256_plain(million));  // the processor's own instructions and without
        std::vector<uint8_t> mixed(300);
        for (size_t k = 0; k < mixed.size(); ++k) mixed[k] = uint8_t(k * 167 + (k >> 3));
        for (size_t n = 0; n <= mixed.size(); ++n) CHECK(sha256({mixed.data(), n}) == sha256_plain({mixed.data(), n}));
    }

    // ---------------------------------------------------------------- disc image
    test_xiso();
    test_game_file();
    test_input_hardening();
    test_mmx();
    test_host_instructions();
    test_float_conditions();

    if (failures) {
        std::println(stderr, "{} check(s) failed", failures);
        return 1;
    }
    std::println("all tests passed");
    return 0;
}
