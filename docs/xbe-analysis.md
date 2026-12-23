# default.xbe — first analysis

Source: `Grabbed by the Ghoulies (USA) (En,Fr,De,Es,It)` dump, `default.xbe` (4,554,752 bytes).
Generated with `tools/analysis/xbeinfo.py`; raw output in `analysis/xbeinfo.json`.

## Identity
- **Type:** retail XBE (entry point and kernel thunk decode with the retail XOR keys)
- **Title:** Grabbed by the Ghoulies, title ID `4D530053` (MS-083), region `1` (North America), version 1
- **Build timestamp:** 2003-09-24 17:54:09 UTC
- **Debug path left in the header:** `c:\source_24.09.03.0028\Ghoulies\game\XBox_Release\GrabbedByTheGhoulies.exe`
  (the build was made from a source snapshot dated 24.09.03, matching the timestamp)

## Memory layout
- Base `0x00010000`, image size 5,644,160 bytes (~5.4 MB)
- Entry point `0x0014FAE9` (in `.text`)
- Kernel thunk table `0x00202EA0` (start of `.rdata`), TLS directory `0x00203468`
- Stack commit 64 KB; heap reserve 1 MB / commit 4 KB; init flags `0x80000005`

## Sections
| Section | Size | What it is | Plan |
|---|---|---|---|
| `.text` | 1,408 KB | Game code + statically linked XAPI, LIBCMT, LIBCPMT | Lift (game); replace XAPI/CRT by signature |
| `.rdata` | 1,190 KB | Constants, kernel thunks | Data |
| `.data` | 2,188 KB virtual (1,055 KB on disk) | Globals; rest is BSS | Data |
| `D3D` | 77.5 KB | Direct3D 8 (Xbox) | **Replace** → Vulkan layer |
| `D3DX` | 3.6 KB | D3DX helpers | Replace or lift |
| `XGRPH` | 129.4 KB | XGraphics (texture swizzle, etc.) | Replace (swizzle) or lift |
| `DSOUND` | 121.3 KB | DirectSound | **Replace** → SDL/miniaudio |
| `XACTENG` | 43.0 KB | XACT audio engine (wave/sound banks) | Replace, or lift on top of our DSOUND |
| `WMADEC` | 100.1 KB | WMA decoder | Lift, or replace with FFmpeg |
| `XPP` | 24.2 KB | Peripherals (controllers, memory units) | **Replace** → SDL input |
| `DOLBY` | 28.4 KB | Dolby Digital encoder (DSP code for the audio APU) | Drop: run stereo/surround on the host |
| `BINK*` (16 sections) + `BINKDATA` | ~91 KB + 61.5 KB | RAD Bink video decoder + blitters | Lift (likely MMX-heavy) or replace with FFmpeg's Bink decoder |
| `$$XTIMAGE`, `$$XSIMAGE`, `dirtydisk_bitmap`, `.XTLID` | ~48 KB | Dashboard icons, dirty-disc screen, title IDs | Not code |

**Key point:** most of the Microsoft libraries sit in their own named sections, so their boundaries are known for free. Only XAPI and the C/C++ runtime are mixed into `.text` and need signature matching.

## XDK libraries
All nine libraries are the same build, **XDK 1.0.5659 QFE 1** (approved, non-debug):
XAPILIB, D3D8, D3DX8, XGRAPHC, XBOXKRNL, LIBCMT, LIBCPMT, XACTENG, DSOUND.
One XDK version throughout makes signature matching much simpler.

## Kernel imports — 116 functions
See `analysis/kernel_imports.md` for the full list by subsystem. Summary:
- NT syscalls (files, sync, memory, threads): 28
- Kernel scheduler / sync / time (Ke/Kf): 23
- Memory manager (Mm): 12
- Rtl runtime: 10
- HAL: 7; Ex: 6; data exports/keys: 6; Xc crypto: 5; Av video: 4; Io: 4; Xe section loading: 4; Ps threads: 3; Ob: 2; Fsc: 1; Dbg: 1

Many of these exist only for the libraries we're replacing (interrupt hookup, `MmClaimGpuInstanceMemory`, PCI space, Av display modes, contiguous memory for GPU/APU). Once D3D/DSOUND are replaced at API level, the kernel surface the game and XAPI actually need is noticeably smaller. Crypto (SHA/HMAC/signature) is most likely save-game signing.

## Other notes
- `movie/` assets (hash-named) are presumably Bink videos, given the BINK sections; `xwavebank/` holds XACT wave banks (one is 298 MB, probably music), and the WMADEC section suggests WMA-compressed audio. To be confirmed by inspecting file headers.
- `cdx.xbe` + `cdxmedia/`, `Videos/` and `Other PNGs/` are the bonus demo/trailer launcher and its content, not part of the game. The features page offers "Play Demos" when `D:\cdxmedia\cdx.inx` is there (`0xD85A0`) and starts `cdx.xbe` for it (`0xD8400`), which the runtime can't: it says the list isn't there (`demo_launcher_list` in `kernel_io.cpp`), and the game leaves the choice out.
- Asset and folder names are 32-bit hashes; the game's file-loading code will reveal the hash function.

## Other releases
The USA and Europe/Australia retail discs have separate SHA-256 entries in `kBuilds` in `recomp/src/build.hpp`. The PAL disc is certificate version 2, region 4, and uses the same section addresses, sizes and bytes as the USA disc. Both use the runtime addresses in `game.hpp`. The Japan/Asia disc is certificate version 3, region 2, with different code and data addresses. The lifter resolves its code anchors and section boundaries, and `recomp/runtime/host/japan_layout.hpp` records the native runtime's address and Direct3D field translations. `select_build` uses the exact SHA-256 to approve a release and uses the certificate to describe unknown executables.

How the USA facts are found in another build (`game.hpp`, "Other builds"):
- the XDK symbols: XbSymbolDatabase runs when `qilin lift` does (`recomp/src/xdk_scan.cpp`); on the USA disc it gives the 390 rows the committed `xdk_symbols.inc` had, exactly (`qilin xdk-symbols <game>` prints them);
- every code address `game.hpp` records (116: the lifted library functions, start-up roots, native replacements, the C runtime's conventions, the region boundaries, the runtime's hooks) has an anchor in `recomp/src/anchors.inc`, made by `qilin anchors` from the USA build: the XDK symbol named there (30) or a byte pattern (86) that matches only there, with calls' displacements and in-image addresses masked (`recomp/src/shape.cpp`). Lifting the USA build checks every anchor finds exactly its address;
- .text's regions are derived from the anchors at their boundaries (XAPI's `IsBadReadPtr`, Rare's first library function, the C runtime's first function, the first funclet), the replaced libraries' ranges from their sections (XACTENG, XGRPH, D3DX, BINK…, WMADEC); on the USA build both must equal what `build.hpp` and `game.hpp` record;
- D3D's globals come from the symbols (`D3D_g_pDevice`, `D3D_g_RenderState`, `D3D_g_DeferredTextureState`, `D3D_g_Stream`), the render-state slots as `D3D_g_RenderState + 4 × state` in XDK 5659's numbering, checked against each `D3DRS_*` the database names.

Lifting an unchecked build stops (exit 3), naming what wasn't found, else what the runtime still has only the USA addresses of (`kRuntimePinned`: game data such as the frame clock's globals, D3D's and DirectSound's internals it calls, the C runtime's initializer tables), and the SHA-256, timestamp, title ID and regions to pin it with.

**Saves.** XAPI names a title's saves by the title ID in the running XBE's certificate (`partition1/UDATA/4d530053/` in the data folder) and signs them with a key derived from the certificate's signature key. The USA, PAL and Japan/Asia releases use the same title ID. Save transfer between releases has not been tested.
