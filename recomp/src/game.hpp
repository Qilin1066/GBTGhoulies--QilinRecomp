// The one build of the game this port supports, and everything the analysis
// has established about it: the single place game-specific addresses live
// (docs/code-analysis.md). Another executable (--any-build, the tests'
// synthetic ones) gets none of it: the tools fall back to what its XBE says.
#pragma once

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "build.hpp"
#include "cfg.hpp"
#include "lifter.hpp"
#include "regions.hpp"
#include "shape.hpp"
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
// Lifted functions the runtime runs code before and after (rt::before_entry,
// rt::after_return): the projected shadows' (game_fixes.cpp). The runtime
// has their data's addresses in this layout only, so a build laid out
// otherwise (Japan/Asia) is lifted without them.
inline const std::vector<uint32_t> kShadowHooks = {
    0x1211E0,  // an actor's shadow: its light, and the actor added to the frame's casters
    0x0FE480,  // which of the frame's casters get their shadow drawn
    0x121160,  // a caster's distance from the camera
    0x0FE4D0,  // whether a caster's surroundings are in view
    0x1238F0,  // the nearest effect's light
    0x052270,  // the nearest of the level's lights
    0x0FE5A0,  // a caster's silhouette
    0x064820,  // the shadow laid on the floor
    0x05DA50,  // a cloth's silhouette
    0x1162F0,  // the dead imps' marks on the floor: their fade
    0x115BB0,  // the cloths' (curtains, webs, flags) step
    0x102500,  // a cloth's points moved on by one step
    0x1151F0,  // whether a cloth has come to rest
    0x114090,  // whether a cloth's shadow is in view
};
// 0x64820 reads two constants through the runtime (rt::shadow_cell_edge).
inline constexpr uint32_t kShadowFloor = 0x64820;
inline const std::set<uint32_t> kShadowCellEdges = {0x32B244, 0x32B3A4};
// The same, for what goes by the frame in the scenes and their characters (time_world.cpp).
inline const std::vector<uint32_t> kTimeWorldHooks = {
    0x084E50,  // the camera of the scenes where buttons are pressed in time: its jolt at each beat
};
// The same for what moves by the frame and not by the time step
// (time_actors.cpp), in this layout only too.
inline const std::vector<uint32_t> kTimeActorHooks = {
    0x033C80,  // the frame's start, once a frame
    0x048F90,  // the camera's shakes
    0x03FB80,  // the pieces of a broken thing
    0x044A90,  // a bit of a room's scenery thrown off
    0x0446A0,  // those bits moved on
    0x10CFE0,  // one of them moved by one step
    0x06EA00,  // the ghouly key
    0x06CFD0,  // the key that breaks
    0x076720,  // an electric effect's sparks
    0x057450,  // a portrait's blink
    0x05D710,  // a cloth whose texture ripples, drawn
    0x076390,  // the dust puffed from a ghoul's bones
    0x0CBD90,  // a thing thrown at its target
    0x1488D0,  // its flight
    0x080200,  // a character's fall in a leap
    0x133E50,  // the same when knocked down
    0x09FA80,  // the blunderbuss's shots, one after the other
    0x07D5A0,  // the right stick let go with a gun in hand
};
// The functions that shaking free, flickering lights and the rest of
// time_ui.cpp are timed at, in this layout only too.
inline const std::vector<uint32_t> kTimeUiHooks = {
    0x109810,  // whether a stick is being shaken
    0x1185E0,  // the level's light, which a script can have flicker
    0x0FDDA0,  // the room's lamps, some of random colour or reach
    0x0EE560,  // the sound of an effect's particle landing
    0x019B40,  // the sound of a character's step
    0x11B7F0,  // the shimmer's vertices
    0x1301A0,  // the health roulette
};
// The functions that count frames and never read the time step
// (time_more.cpp), in this layout only too.
inline const std::vector<uint32_t> kTimeMoreHooks = {
    0x1137E0,  // the pairs of curtains drawn open or shut
    0x0D9640,  // a menu screen drawn, with a picture that fades in once loaded
    0x0E62F0,  // another
    0x0DDF20,  // another
    0x12C340,  // the screen between scenes, its wait before the picture goes under the text
    0x0475B0,  // another screen, with the same wait
};
// The functions the comfort settings act at (comfort.cpp), in this layout
// only too. (Its game speed is set at 0x33C80, one of kTimeActorHooks.)
inline const std::vector<uint32_t> kComfortHooks = {
    0x049650,  // one shake added to the camera's place or aim
    0x13DD00,  // how far the triggers turn the camera
    0x078840,  // where the camera has to be, round the player
    0x0783A0,  // how far away, there
    0x0784B0,  // how far it swings round by itself, there
    0x130710,  // the player's health on the screen
    0x021120,  // a hit's damage taken from someone's health
    0x08BE60,  // the health a ghoul drains while it holds someone
    0x023740,  // the damage of a button scene, as it ends
    0x0F2920,  // chapter 5's clock
    0x0CFE50,  // a room's time limit, at whose end the Grim Reaper comes
    0x0584D0,  // a message's next state
    0x0F2BB0,  // whether this is the story's first time through, asked by a cutscene that starts
    0x084960,  // the scenes where buttons are pressed in time
    0x086A40,  // whether the right button is pressed there
    0x086B30,  // whether a wrong one is
    0x03DF40,  // an effect started by its name: a scare's red flash
    0x132290,  // the health, score and countdowns drawn
};
// The one thing the game draws solid at a place on the screen (aspect.cpp), in this layout only too.
inline const std::vector<uint32_t> kScreenModelHooks = {
    0x06D6C0,  // the bat over the button to press, in the scenes where buttons are pressed in time
};
// The functions that ask who is played (play_as.cpp), in this layout only too.
inline const std::vector<uint32_t> kPlayAsHooks = {
    0x124420,  // a scene's files asked for, the player's among them
    0x123A30,  // who a script has the player be
    0x046F40,  // the figure on the map between scenes
    0x0576D0,  // the head beside a message
    0x057B00,  // the voice of a message
};
// The functions loading.cpp acts at: the reads, the disc-error screen, movies,
// the opening and the book's pages, in this layout only too.
inline const std::vector<uint32_t> kLoadingHooks = {
    0x0E9E60,  // which file reads are done, once a frame
    0x032700,  // the disc-error screen, which never ends
    0x1071A0,  // a movie opened
    0x1072B0,  // a movie freed
    0x1431B0,  // whether Start was pressed in the opening sequence
    0x12B370,  // the book between scenes, closing and opening again
    0x083D90,  // a page of the book turned, in its menus
    0x11CFB0,  // the pause menu's book, opening and closing
};
// The heaviest loops of a scene's first frame, done in scene_start.cpp, in this
// layout only too.
inline const std::vector<uint32_t> kSceneStartHooks = {
    0x166780,  // the C runtime's qsort, for a scene's 28-byte records
    0x052660,  // a function called for each point of a light map
};
// The loops that move the cloths, done in cloth.cpp, in this layout only too.
// Each reads its arguments, the cloth and the constants of the image, writes
// to the cloth alone, and is made to find nothing to go through by a count of
// the cloth's that its return puts back.
inline const std::vector<uint32_t> kClothHooks = {
    0x102280,  // the springs between the points
    0x10C340,  // the springs against a room's triangles
    0x114910,  // the points against people and the planes round a cloth
    0x04B800,  // the points' normals and greys
};
// The loops that unpack the game's files (zlib's), done in unpack.cpp, in this
// layout only too. Each hook goes nearly to the end and leaves the function the
// state to finish from: its arguments' memory, or its own copies of them.
inline const std::vector<uint32_t> kUnpackHooks = {
    0x164EF0,  // inflate_fast
    0x163DA0,  // adler32
};
// Small loops, most of a scene's first frame, done whole in scene_setup.cpp, in this
// layout only too: rt::instead_of says whether one was, and the lifted function
// runs where it wasn't. Each does what the function does to the memory, to the
// registers its caller reads and to the stack, its `ret` with it.
inline const std::vector<uint32_t> kInsteadHooks = {
    0x036030,  // a resource by its name, in a list
    0x034A70,  // a part of an open bundle by its name
    0x112560,  // which cells of a floor lie level with those round them
    0x10B1F0,  // a cloth's points and springs, made of a mesh
    0x0551A0,  // which triangles of a mesh's cell a line goes through (in play too)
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

// A table of constants at 0x2075C4 whose two words happen to fall inside C
// runtime functions (on a jle and a mov): not entries.
inline const std::vector<uint32_t> kDataPointerExclusions = {0x16C509, 0x16FB08};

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
    c.data_pointer_exclusions = kDataPointerExclusions;
    return c;
}

// ---- Other builds (build.hpp's descriptions): how the facts above are found
//
// Every address above that is code has an anchor (anchors.inc, made by
// `qilin anchors` from the pinned build): the XDK symbol XbSymbolDatabase
// names there, or a byte pattern that matches only there. Lifting the
// pinned build checks each finds exactly its address, and that what is
// derived from them is what is recorded here: .text's regions from the
// anchors at their boundaries (each region's first function: XAPI's
// IsBadReadPtr, Rare's first library function, the C runtime's first, the
// first exception-handling funclet), the libraries' ranges from their
// sections. Lifting an unchecked build finds and derives the same, and
// stops naming what it couldn't find and what the runtime still has only
// the pinned build's address of (kRuntimePinned).

// The addresses the runtime hooks or calls by name (gen/build.cpp's
// kBuildAddresses, host::build_address), found through their anchors.
struct RuntimeAddress {
    std::string_view name;
    uint32_t pinned;
};
inline const std::vector<RuntimeAddress> kRuntimeAddresses = {
    {"camera projection and frustum", 0xF5FD0},
    {"game main", 0x32390},                 // the game's main(), which the start-up calls (run.cpp)
    {"XapiInitProcess", 0x151011},          // XAPI's process initialisation (run.cpp)
    {"frame clock", 0x0FC030},              // d3d.cpp
    {"screen update a", 0x12BC80},          // game_fixes.cpp
    {"screen update b", 0x12BDD0},          // game_fixes.cpp
    {"Bink MMX probe", 0x162840},           // xapi.cpp
    {"QueryPerformanceCounter", 0x14C29C},  // xapi.cpp
    {"OutputDebugStringA", 0x14B924},       // xapi.cpp
    {"XInitDevices jump", 0x1FDD30},        // xinput.cpp: a jump to XInitDevices, which the game calls
};

// Runtime globals read from absolute memory operands in anchored functions.
// The offsets and instruction forms describe the retail code we have verified.
struct RuntimeData {
    std::string_view name;
    uint32_t function, offset, pinned;
    ZydisMnemonic mnemonic;
    uint8_t operand;
    std::string_view section;
};
inline constexpr RuntimeData kRuntimeData[] = {
    {"active camera", 0xF5FD0, 0, 0x5077A8, ZYDIS_MNEMONIC_MOV, 1, ".data"},
    {"projection depth cap", 0xF5FD0, 0xA, 0x32B35C, ZYDIS_MNEMONIC_MOVSS, 1, ".rdata"},
    {"Bink MMX cache", 0x162840, 4, 0x336894, ZYDIS_MNEMONIC_MOV, 1, ".data"},
    {"Bink MMX switch", 0x162840, 0x53, 0x54D9E0, ZYDIS_MNEMONIC_MOV, 0, ".data"},
};

// XDK functions the symbol database doesn't name, identified by reading
// them: added to the build's symbol table after the scan's (the runtime
// replaces or calls them by name).
struct ExtraSymbol {
    uint32_t pinned;
    std::string_view library, name;
};
inline const std::vector<ExtraSymbol> kExtraSymbols = {
    {0x173F30, "D3D8", "D3DDevice_BlockUntilIdle"},
    {0x175C90, "D3D8", "D3DDevice_CreateSurface2"},
    {0x1778F0, "D3D8", "D3DTexture_GetLevelDesc"},
    {0x177980, "D3D8", "D3D_AllocContiguousMemory"},
    {0x17F890, "D3D8", "Direct3D_SetPushBufferSize"},
};

// .text's region boundaries: the first function of each region after the
// game (.text's own start and end bound the first and last).
inline const std::vector<uint32_t> kRegionStarts = {0x14A840, 0x152780, 0x165C00, 0x1707B0};

// The XDK the pinned build links (every library 1.0.5659): what D3D's data
// layout and the derived offsets in the runtime (d3d.cpp) assume.
inline constexpr uint16_t xdk_build(std::string_view) { return 5659; }

// Library ranges that are whole sections: [the first section's start, the
// end of the last section of that name prefix), or to the next section's
// start (BINK's blitters run up to XACTENG).
struct SectionRange {
    std::string_view first;   // the section's name, or a prefix with "*" ("BINK*")
    bool to_next = false;     // end at the next section's start, not the last's end
};
inline const std::vector<SectionRange> kSectionLibraries = {{"XACTENG"}, {"XGRPH"}, {"D3DX"}, {"BINK*", true}, {"WMADEC"}};

// What the runtime still knows only by the pinned build's address: game
// data, D3D's and DirectSound's internals it calls or reads, XAPI's and the
// C runtime's start-up tables. An unchecked build stops on these until each
// is found by shape and handed to the runtime as kRuntimeAddresses are.
struct PinnedOnly {
    std::string_view where;
    std::vector<uint32_t> addresses;
};
inline const std::vector<PinnedOnly> kRuntimePinned = {
    {"run.cpp: the C runtime's initializer tables, _FPinit's pointer, the TLS size",
     {0x32C800, 0x32C80C, 0x32C810, 0x32C834, 0x32C838, 0x32C84C, 0x337A88, 0x549528}},
    {"d3d.cpp: the frame clock's globals",
     {0x5096B8, 0x5096BC, 0x5096C0, 0x5096C4, 0x5096C8, 0x5096D0, 0x5096E0, 0x5096E4, 0x50E0D8, 0x32B180, 0x32B184}},
    {"d3d.cpp: D3D's internal functions it calls",
     {0x1715E0, 0x171F40, 0x172DA0, 0x172EE0, 0x172F90, 0x173000, 0x1731A0, 0x1739F0, 0x174080, 0x174170, 0x175890, 0x175970,
      0x175B90, 0x179FE0, 0x17AF60, 0x17B080, 0xF7270}},
    {"d3d.cpp: return addresses inside D3D's lifted resource code", {0x1758B2, 0x17B546}},
    {"d3d.cpp: D3D's data (dirty-bit and state tables, push-buffer sizes, viewports, fog, shader constants)",
     {0x17F798, 0x17FAB8, 0x17FB78, 0x17FC28, 0x17FCF8, 0x17FD10, 0x17FD90, 0x180144, 0x180D50, 0x184360, 0x184478, 0x1845AC, 0x1845B0,
      0x203730, 0x203734, 0x20A148, 0x20A260, 0x32CF41, 0x32CF60, 0x32CF70, 0x32CF80, 0x434240}},
    {"d3d.cpp, aspect.cpp: the game's display formats and widescreen flag, the comic pages' widening, the button scenes' bat", {0x42A460, 0x5077F8, 0x509703, 0x4231BC, 0x6D6C0}},
    {"dsound.cpp: the HRTF lookup and DirectSound's stream vtables", {0x1E3B88, 0x1E34AC, 0x32B100, 0x20A028, 0x20A038}},
    {"game_fixes.cpp: the screen transitions' globals and calls", {0x12C830, 0x32B244, 0x39510, 0x431370, 0x5096C0, 0x510F80}},
    {"game_fixes.cpp: the projected shadows' functions and casters",
     {0x1211E0, 0x121160, 0xFE4D0, 0x1238F0, 0x52270, 0xFE480, 0xFE5A0, 0x64820, 0x5DA50, 0x1747B0, 0x50E374, 0x50E384, 0x32B244, 0x32B3A4, 0x5077A8, 0x509B74, 0x509C20, 0x50D71C,
      0x50D720, 0x50D724, 0x50D763, 0x511B20, 0x511B70, 0x5120F0, 0x54DD7C}},
    {"game_fixes.cpp: the imps' marks, and the cloths and their shadows",
     {0x1162F0, 0x5462F0, 0x5462F8, 0x32B124, 0x115BB0, 0x4312C4, 0x102500, 0x1151F0, 0x32B10C, 0x32B200, 0x114090, 0x159BA0, 0x5077A8}},
    {"time_world.cpp: the button scenes' camera", {0x84E50, 0x5096C0, 0x54DD7C}},
    {"time_actors.cpp: what moves by the frame, and its data",
     {0x33C80, 0x48F90, 0x3FB80, 0x44A90, 0x446A0, 0x10CFE0, 0x6EA00, 0x6CFD0, 0x76720, 0x57450, 0x5D710, 0x76390, 0xCBD90, 0x1488D0, 0x80200, 0x133E50, 0x9FA80, 0x7D5A0, 0x5096C0, 0x4312C4, 0x4E1738,
      0x511B20, 0x4E60B8, 0x4E60BC, 0x5462B0}},
    {"time_ui.cpp: what goes by the frame, and its data",
     {0x109810, 0x1185E0, 0xFDDA0, 0xEE560, 0x19B40, 0x11B7F0, 0x1301A0, 0x11E9C9, 0x5096C0, 0x4DEA58, 0x50E944, 0x50E94C, 0x509B7C, 0x510648,
      0x51064C, 0x511B40, 0x32B314, 0x433BE8, 0x433C60, 0x50E950, 0x50E948, 0x509B3C}},
    {"time_more.cpp: what counts frames, and its data",
     {0x1137E0, 0xD9640, 0xE62F0, 0xDDF20, 0x12C340, 0x475B0, 0x5096C0, 0x4312C4, 0x4DEA58, 0x50E388, 0x54632C, 0x546348}},
    {"comfort.cpp: the functions the comfort settings act at, and their data",
     {0x49650, 0x13DD00, 0x130710, 0x21120, 0x22089, 0x8BE60, 0x23740, 0xF2920, 0xCFE50, 0x584D0, 0xF2BB0, 0x84960, 0x86A40, 0x86B30, 0x3DF40, 0x132290, 0x33C80, 0x4312C4,
      0x78840, 0x783A0, 0x784B0, 0x434014, 0x5493E0, 0x4E1C34, 0x4DE9AC, 0x511B38, 0x50DD80, 0x5077A8,
      0x30F144, 0x50EA9C, 0x433BE8, 0x51248C, 0x50E768, 0x4EE1EC, 0x4EE1F0, 0x506534, 0x506C60, 0x433C14, 0x5122F0}},
    {"loading.cpp: the reads, the disc-error screen, movies and the opening",
     {0xE9E60, 0x32700, 0x1071A0, 0x1072B0, 0x1431B0, 0xF72D0, 0x506624, 0x4DEDAC, 0x54632C, 0x4DD8F8, 0x50E0B4, 0x510F5C}},
    {"scene_files.cpp: the scenes, the screens between them and the books", {0x42AC80, 0x43147C, 0x422078}},
    {"play_tools.cpp: a scene started again, photo mode, the scene's clock, a challenge's medals and the saves that wait",
     {0x11EB30, 0x4A310, 0xF2780, 0x510E58, 0x510ED8, 0x510F5C, 0x430D0C, 0x506C74, 0x50E788, 0x50E78C, 0x511B64, 0x4312DC, 0x510CE8, 0x5096C0,
      0x51248C, 0x30F144, 0x50E768, 0x4EE1EC, 0x5493E0, 0x4E1C34, 0x4DE9AC, 0x433BE8, 0x511B40, 0x4E16A0, 0x50EA9C, 0x5043CC,
      0x430D94, 0x506C90, 0x506C84, 0x10E450, 0xF3590, 0x5462E4, 0x4E17C8, 0x4E17CC, 0x4E17D8, 0x4E17DC, 0x5251FC, 0x525B84, 0x505680, 0x54597C,
      0x512C6C, 0x5149F8, 0x5138D0, 0x512F48, 0x512B78, 0x506C6C, 0xF3290, 0x10DA80, 0xF32F0, 0x4E1A34, 0x10E800, 0x10E850,
      0x5064E0, 0x5064D8, 0x512B74, 0x51056C, 0x511B48}},
    {"xinput.cpp: the port the game listens to, a level's flags and Cooper's health", {0x50E0F8, 0x5493E0, 0x4E1C34, 0x511B40}},
    {"fast_scene.cpp: what tells a room's cutscene",
     {0x510ED8, 0x510F5C, 0x50E788, 0x50E78C, 0x51248C, 0x4EE1EC, 0x510CE8, 0x5493E0, 0x4E1C34, 0x4DE9AC}},
    {"story_skip.cpp: the scene loader's globals, and the message over a page", {0x50E788, 0x510E58, 0x510ED9, 0x510F5C, 0x4EE1EC, 0x584D0}},
};

// Every address with an anchor: the code addresses above and the runtime's.
inline std::vector<uint32_t> anchored_addresses() {
    std::vector<uint32_t> a = kRegionStarts;
    a.insert(a.end(), kLiftedLibraryFunctions.begin(), kLiftedLibraryFunctions.end());
    a.insert(a.end(), kStartupRoots.begin(), kStartupRoots.end());
    for (const Replaced& r : kNative) a.push_back(r.addr);
    for (const Replaced& r : kReplaced) a.push_back(r.addr);
    const Conventions c = conventions();
    for (auto [address, mask] : c.flags_in) a.push_back(address);
    for (auto [address, mask] : c.flags_out) a.push_back(address);
    a.insert(a.end(), c.stack_glue.begin(), c.stack_glue.end());
    a.insert(a.end(), c.returns_past_caller.begin(), c.returns_past_caller.end());
    a.insert(a.end(), kDataPointerExclusions.begin(), kDataPointerExclusions.end());
    for (const RuntimeAddress& r : kRuntimeAddresses) a.push_back(r.pinned);
    for (const RuntimeData& r : kRuntimeData) a.push_back(r.function);
    for (const ExtraSymbol& s : kExtraSymbols) a.push_back(s.pinned);
    std::ranges::sort(a);
    a.erase(std::unique(a.begin(), a.end()), a.end());
    return a;
}

inline const std::vector<Anchor> kAnchors = {
#include "anchors.inc"
};

}  // namespace qilin::game
