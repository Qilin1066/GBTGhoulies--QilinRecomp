// The one build of the game this port supports, and everything the analysis
// has established about it: the single place game-specific addresses live
// (docs/code-analysis.md). Another executable (--any-build, the tests'
// synthetic ones) gets none of it: the tools fall back to what its XBE says.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "build.hpp"
#include "cfg.hpp"
#include "lifter.hpp"
#include "regions.hpp"
#include "xbe.hpp"

namespace qilin::game {

struct Range {
    uint32_t lo, hi;
};
struct Replaced {
    uint32_t addr;
    std::string_view why;
};

// Ghoulies code regions that get lifted whole. XAPI, the CRT and the XDK
// library sections are replaced natively or lifted function by function.
inline const std::vector<Range> kLiftedRegions = {
    {0x11000, 0x14A840},   // the game (XAPI starts with IsBadReadPtr at 0x14A840)
    {0x152780, 0x165C00},  // Rare's libraries
};
// Regions where every function entry is aligned (MSVC /Gy + the game's
// build settings): the game code and Rare's libraries, 16 bytes. Verified:
// all 4,041 directly-called functions there are 16-byte aligned. A
// misaligned entry in these regions needs a direct call to count.
inline const std::vector<Range> kAlignedRegions = {{0x11000, 0x14A840}, {0x152780, 0x165C00}};
inline constexpr uint32_t kAlignment = 16;
// Range in which aligned pointers stored in .rdata/.data are treated as
// candidate code pointers: the game code and Rare's libraries.
inline constexpr Range kDataPointers = {0x11000, 0x165C00};

// The C runtime (LIBCMT) and XAPI aren't lifted as regions: only the
// functions lifted code can reach are (library_closure), and the runtime
// implements the kernel beneath them. The CRT's hand-written assembly breaks
// the usual function contract in a few reviewed places (conventions).
inline const std::vector<Range> kLibraries = {
    {0x14A840, 0x152780},  // XAPI
    {0x165C00, 0x1707B0},  // the C runtime
    {0x1BABA0, 0x1C57D0},  // the XACTENG section
    {0x185440, 0x1A59D8},  // the XGRPH section: XGraphics (resource headers, swizzling, maths)
    {0x184600, 0x185440},  // the D3DX section: D3DX's maths helpers
    {0x1A59E0, 0x1BABA0},  // RAD's Bink video: the BINK section and its blitters (BINK32 … BINK32M)
    // The WMADEC section: the WMA decoder XACT calls for WMA wave-bank entries,
    // pure computation over buffers (lifted as the other decoders are).
    {0x1E3D20, 0x1FCD9C},
};

// Single functions of natively replaced libraries that are lifted all the
// same (pure computation whose exact results matter).
inline const std::vector<uint32_t> kLiftedLibraryFunctions = {
    // DirectSound is replaced natively (it drives the APU), except these pure
    // helpers XACT calls, which compute without touching the hardware and are
    // lifted so their results are the original's: XAudioCalculatePitch (x87
    // log2) with its lock helpers and fyl2x core, and the PCM and Xbox ADPCM
    // WAVEFORMATEX builders (each a jump stub and its body); and its 3D
    // calculator, which XACT uses to turn listener and emitter positions into
    // voice settings (volumes, pitch, filter and HRTF coefficients): CPU maths
    // over XACT's structures, with the full-HRTF table DirectSoundUseFullHRTF
    // installs, and the four start-up initializers that point DirectSound's
    // globals at their static objects.
    0x1C5AF1, 0x1C5849, 0x1C586E, 0x1CB40D, 0x1C5B3B, 0x1C8BDF, 0x1C5B40, 0x1C8C29,
    0x1C8100, 0x1C7446, 0x1C7DDF, 0x1C67F7,  // IDirectSound3DCalculator_Calculate3D, _GetVoiceData and their bodies
    0x1C5AD2, 0x1C9576, 0x1C5A15,            // DirectSoundUseFullHRTF, CHRTFSource_SetFullHRTF5Channel, DirectSoundEnterCriticalSection
    0x1C8E42, 0x1C8E8B, 0x1C8FEE, 0x1C9084, 0x1C90CF, 0x1C91E0, 0x1C9270, 0x1C933F, 0x1C93E1, 0x1C945A,  // the full-HRTF table
    0x1C8D48, 0x1C8D53, 0x1CBAD6, 0x1CBAE1,  // initializers
    0x1C58CB, 0x1C5918, 0x1C5941, 0x1C5978, 0x1C5998, 0x1C59CC, 0x1C59EE, 0x1C8D5E, 0x1C8D85, 0x1C8DBC,
    0x1C8E05, 0x1CB384, 0x1CE3F6, 0x1CE3FF, 0x1CE78B, 0x1CE923,  // the maths they share
    // Direct3D is replaced natively, except its resource code, which is pure
    // computation over the game's allocator (0xF7270): creating textures,
    // surfaces and vertex buffers, surface levels, descriptions and locks, and
    // pixel-shader objects.
    // Lifted, the headers, sizes, pitches and swizzled layouts are exactly the
    // original's. What it calls that touches the GPU or the command buffer
    // (D3D_BlockOnResource, MakeSpace, kick-offs, fences) stays native.
    0x177840,  // D3DDevice_CreateTexture2
    0x1779C0,  // D3DDevice_CreateVertexBuffer2
    0x175C90,  // D3DDevice_CreateSurface2
    0x176E00,  // writes a texture's methods into a recorded push buffer (a fixup), memory only
    0x17B5D0,  // the pixel-container header builder they share
    0x175C00,  // a texture's surface-level header
    0x177900,  // D3DTexture_GetSurfaceLevel2
    0x17B300,  // a level's size, pitch and offset
    0x177950,  // D3DTexture_LockRect
    0x175D40,  // D3DSurface_LockRect
    0x17B530,  // Lock2DSurface
    0x175D20,  // D3DSurface_GetDesc
    0x1778F0,  // D3DTexture_GetLevelDesc (a jump to Get2DSurfaceDesc)
    0x17B240,  // Get2DSurfaceDesc
    0x17B0F0,  // a pixel container's dimensions
    0x17AE00,  // format tables
    0x175A40,  // D3DResource_GetType
    0x175930,  // whether a surface is a level of a texture
    0x1759B0,  // D3DResource_AddRef
    0x175300,  // D3DDevice_CreatePixelShader: {refs, created, &def, a copy of the D3DPIXELSHADERDEF}
    0x175350,  // D3DDevice_DeletePixelShader
    0x177980,  // D3D_AllocContiguousMemory: the game's allocator with alignment flags
    0x173EC0,  // D3DDevice_GetTransform: reads the device's matrices
    0x179FE0,  // the device's default state: identity transforms, render and texture-stage state defaults
    0x1731A0,  // a vertex shader declaration's constant loads (size, or written out)
    0x173000,  // a vertex shader declaration into the shader object's attribute slots
    0x172F90,  // a vertex program into the shader object's push-buffer form
    0x172EE0,  // LoadVertexShader's shadow copies (program at device +0x1098, constants at 0x180D50)
    0x175970,  // a surface's internal reference (and its texture's)
    0x175B90,  // dropping one (freeing the resource at none)
    0x175890,  // D3D_DestroyResource: waits for the GPU, drops private data, frees header and data
    0x175840,  // a resource's private data (SetPrivateData) dropped
    0x17B080,  // a depth buffer's largest depth value, into the device (+0x944)
    0x174080,  // a depth buffer's format bits (+0x948)
    0x17AF60,  // the render target's anti-aliasing mode (+0x19FC)
    0x171F40,  // D3D_CommonSetMultiSampleModeAndScale: the device's multisample scale and viewport
    0x1782C0,  // float to int, truncating (cvttss2si)
    0x173900,  // the fixed-function viewport program's GPU methods (into the push-buffer sink)
    0x172DA0,  // the fixed-function vertex shader object (0x184478) for an FVF
    0x173610,  // D3DDevice_SetStreamSource: the stream table (0x1842A0), references and dirty bits; no GPU commands
};

// Entry points the runtime calls itself: XAPI's process start-up (heap,
// drive letters), which XAPI's main-thread procedure (0x14FA75) runs first,
// and the D3D internals the native D3D calls (the device's default state,
// the fixed-function shader object for an FVF).
inline const std::vector<uint32_t> kStartupRoots = {0x151011, 0x179FE0, 0x172DA0, 0x1731A0, 0x173000, 0x172F90, 0x172EE0, 0x1C8D48, 0x1C8D53, 0x1CBAD6, 0x1CBAE1, 0x175890, 0x1C8E42, 0x1C8E8B, 0x1C8FEE, 0x1C9084, 0x1C90CF, 0x1C91E0, 0x1C9270, 0x1C933F, 0x1C93E1, 0x1C945A, 0x175970, 0x175B90, 0x17B080, 0x174080, 0x17AF60, 0x171F40};

// Functions inside lifted regions that belong to a library we replace, and
// that only that library calls. They aren't lifted: once the library is
// replaced, nothing calls them. `qilin lift` fails if anything it lifts could
// reach one (see check_replaced).
// (Bink's helpers in the Rare code were here while Bink was to be replaced;
// it's lifted now, with them.)
inline const std::vector<Replaced> kReplaced = {};

// Functions the runtime replaces natively instead: never lifted, and the
// closure doesn't follow them. Each needs a registered replacement.
inline const std::vector<Replaced> kNative = {
    {0x12BC80, "a screen transition's update: a timer landing on exactly zero stalled it (game_fixes.cpp)"},
    {0x12BDD0, "another screen transition type's update, with the same countdown (game_fixes.cpp)"},
    {0x0FC030, "the game's frame clock (first thing each frame): its time step from the vblanks since the last present, or with the frame rate unlocked, from the host's clock"},
    {0x1517B9, "XAPI start-up patch of kernel code for known kernel builds (cli; mov [kernel], …; sti)"},
    {0x151B45, "XAPI's shutdown notification (registered with HalRegisterShutdownNotification at 0x32CF18): reloads the GDT; the runtime never shuts the console down"},
    {0x14B924, "OutputDebugStringA: int 0x2D, the kernel debugger's print service; the runtime prints the string"},
    {0x14C29C, "QueryPerformanceCounter: rdtsc; the runtime reads the host clock"},
    {0x162840, "Bink's MMX probe (pushfd/popfd on the ID flag, then cpuid): the runtime answers as the Xbox's Pentium III, which has MMX"},
};
// A library's own data section holding tables of its functions: Bink's
// blitter tables in BINKDATA point into the BINK… sections.
inline constexpr std::string_view kLibDataSection = "BINKDATA";
inline constexpr Range kLibDataPointers = {0x1A59E0, 0x1BABA0};

inline Conventions conventions() {
    constexpr uint8_t ZF = 8;
    Conventions c;
    // x87 maths: a classifier returns ZF (operand is inf/NaN), the next
    // routine branches on it.
    c.flags_out = {{0x16B7A5, ZF}, {0x16B7E8, ZF}};  // load-and-classify helpers
    c.flags_in = {{0x16751D, ZF}, {0x1706FD, ZF}};    // asin / acos cores
    c.stack_glue = {
        0x165F80,  // strchr's shared exit: lea eax, [edx-1]; pop ebx; ret
        0x166D58,  // __SEH_prolog: builds the caller's frame
        0x166D93,  // __SEH_epilog: tears it down
        0x1675FB,  // pop eax; pop ecx; xchg [esp], eax; jmp eax (calls a __finally block)
        0x1679A8,  // __EH_prolog
        0x16B7FE,  // x87 maths epilogues: pop the saved control word, return
        0x16B80B,
        0x16B849,
    };
    return c;
}

// The control-flow pass's settings: for the supported build, what the
// analysis established; for any other executable (--any-build, the tests'
// synthetic ones), only what its XBE says: the whole of .text one lifted
// region, nothing aligned.
inline CfgConfig cfg_config(const Xbe& xbe, bool supported) {
    CfgConfig c;
    const bool known = supported && !kTextRegions.empty();
    for (const XbeSection& s : xbe.sections)
        if (s.name == c.gap_section) {
            c.dataptr_lo = s.va;
            c.dataptr_hi = s.file_end();
            if (!known) c.text_regions = {{s.name, s.va, s.file_end(), true}};
        }
    if (!known) return c;
    c.dataptr_lo = kDataPointers.lo;
    c.dataptr_hi = kDataPointers.hi;
    c.text_regions = kTextRegions;
    for (const Range& r : kAlignedRegions) c.aligned_regions.emplace_back(r.lo, r.hi);
    c.alignment = kAlignment;
    c.lib_data_section = kLibDataSection;
    c.lib_dataptr_lo = kLibDataPointers.lo;
    c.lib_dataptr_hi = kLibDataPointers.hi;
    // What the runtime calls and the replaced libraries' functions lifted one
    // by one are functions however the code reaches them. `qilin lift` stops
    // if one isn't a function's entry.
    c.entries = kStartupRoots;
    c.entries.insert(c.entries.end(), kLiftedLibraryFunctions.begin(), kLiftedLibraryFunctions.end());
    // Pointer tables into the unaligned library code: the C runtime's only.
    // (So found: _purecall, 0x1660AB, in XGraphics' vtables. Over all of
    // kLibraries, Bink's and XGraphics' tables of labels gave entries in
    // the middle of hand-written code that don't lift.)
    c.library_tables.emplace_back(0x165C00, 0x1707B0);
    // A table of constants at 0x2075C4 whose two words happen to fall
    // inside C runtime functions (on a jle and a mov): not entries.
    c.data_pointer_exclusions = {0x16C509, 0x16FB08};
    return c;
}

}  // namespace qilin::game
