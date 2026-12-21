# GBTGhoulies--QilinRecomp

**Plays on Windows, macOS, Linux and iPad / iPhone (iOS).** The Mac download installs it on your iPad or iPhone.

A static recompilation of **Grabbed by the Ghoulies** (Rare / Microsoft Game Studios, original Xbox, 2003) into portable C++23 with a Vulkan 1.3 renderer, for 64-bit Windows, Linux and macOS on x86-64 or ARM64. Any GPU with a Vulkan 1.3 driver is in scope, down to the Raspberry Pi 4 (Mesa 24.3+). Macs run it through MoltenVK: the download needs macOS 14.5 or later (the game is compiled on your Mac with Apple's Command Line Tools, which need it); built from source, the game itself runs from macOS 10.15.

> **No game data is included, and none ever will be.** You need your own copy of the game: the USA release (MS-083), as an Xbox disc image (the Windows download) or extracted to a folder holding `default.xbe` and the disc files. You point the game at it the first time you play.

## Your disc

**Releases** (`recomp/src/build.hpp`, `kBuilds`):

| Release | Title ID | Certificate regions | `default.xbe` | This port |
|---|---|---|---|---|
| **USA**, `MS-083` | `4D530053` | 1 (North America) | built 24 September 2003, SHA-256 `a2a5bbe51ecc11392612bad30ee4238b796d4d0ed7262e7d23dc4120388294b1` | ✅ supported (pinned by its SHA-256) |
| Europe (21 November 2003) | `4D530053` (assumed: no disc read) | 4 (the rest of the world) | not read yet | ⚠️ unchecked: recognised, can't be built yet |
| Japan (29 April 2004, グーリーズ) | `4D530053` (assumed: no disc read) | 2 (Japan) | not read yet | ⚠️ unchecked: recognised, can't be built yet |

An unchecked release is recognised by its certificate (title ID and game regions), but it can't be built yet: this port has only been checked against the USA release, and the game still needs some addresses the runtime knows only in the USA build (`recomp/src/game.hpp`, `kRuntimePinned`). `qilin identify` names it as such, with its `default.xbe`'s SHA-256, timestamp, title ID and regions (exit 3, `"build"` and `"checked": false` in its JSON); `qilin lift` goes as far as it can and lists what it found and what is missing. A `default.xbe` with the USA certificate whose SHA-256 isn't the USA one is refused as changed or damaged: extract it from your disc again. `qilin_run` runs only the `default.xbe` the game was built from (the SHA-256 the lift records in `gen/build.cpp`).

**Please report another release:** open an issue with what the launcher or `qilin identify <folder> --json` says (its SHA-256, timestamp, title ID and regions), and if you build from source, the end of what `qilin lift <folder>/default.xbe --out gen` prints. That is what's needed to describe and pin it.

**Saves:** the game's saves are kept by the certificate's title ID (`partition1/UDATA/4d530053/` in the data folder), so a release with the same title ID uses the same save folder as the USA one. Whether it accepts the USA release's saves depends on its certificate's signature key, which the game signs its saves with: untested, as no other release's disc has been read. A release with another key would take the USA saves for damaged ones, so back the folder up before trying one.

**What to choose:**
- the Windows download: your Xbox disc image (`.iso` or `.xiso`), which the launcher extracts once on your computer with the download's own `qilin extract`, or the extracted disc folder;
- Linux, macOS and the source: the extracted disc folder only, holding `default.xbe` and the `bundles`, `demand` and `xwavebank` folders (extract the image with extract-xiso, xdvdfs or `qilin extract <image> --out <folder>`). A disc image chosen there is named and told to be extracted.

Nothing is uploaded.

**Make one from your own console:** dump your own disc (this repository has no dumping guide); [`docs/platforms.md`](docs/platforms.md#what-the-player-gives-it) says what the downloads take.

**Check your dump:** `default.xbe`'s SHA-256 (the USA release's, in the table), else its certificate's title ID and regions (`recomp/src/identify.hpp`), and the `bundles`, `demand` and `xwavebank` folders. `qilin identify <folder> --json` checks it (the launcher runs it when you choose the disc) and prints `This is Grabbed by the Ghoulies (USA), MS-083 (built 24 September 2003): the right disc.` Another game is named from its own `default.xbe` ("This extracted disc is <game> (<region>, <ID>, version <n>), not Grabbed by the Ghoulies. This download is for …"); another release as "This extracted disc is Grabbed by the Ghoulies (Europe), MS-083 version <n>: a release this port knows by its certificate (SHA-256 …, timestamp …, title ID 4D530053, regions 4 (Europe)), but has only been checked against the USA release. It can't be built yet: … Please report it with its SHA-256."; a changed one as "… isn't the one this port was checked against: its SHA-256 is …, not …. It has been changed (patched) or damaged: extract it from your disc again.".

## Features

The settings are in the game's own menu (F1 or Esc; on a controller, Back and Start together).

In F1, tick **Original** to compare the original picture with your current display settings. Untick it to restore your settings.

### Picture

- **Widescreen and ultrawide** — 4:3, 16:10, 16:9, 21:9 and 32:9, or the screen's own shape; the cameras see more at the sides rather than stretching.
- **HUD placement** — on screens wider than 4:3 the HUD sits at the screen's edges, in the middle 4:3 or stretched as the game draws it; or moved in from the screen's edges, each corner of it together, by insets you choose (Custom, 0–25%).
- **Higher render resolution** — 1× to 4× the original 480 lines, or matched to the window's size.
- **SMAA, AMD FSR 1 and FSR 3** — SMAA anti-aliasing, FSR 1 upscaling with adjustable sharpness, and FSR 3's temporal anti-aliasing and upscaling of the 3D scene (the HUD drawn whole after it).
- **Anisotropic filtering** — up to whatever the graphics card offers, for sharper textures at an angle.
- **CRT look** — optional scanlines and phosphor stripes, besides sharp whole-multiple scaling, fit or fill.
- **Texture packs** — replacement textures loaded from the data folder, and the game's own textures saved out to make them.

### Performance

- **Higher frame rates** — 30 (the original), 60, the display's refresh rate or unlimited, with the game moving by real time at any of them.
- **Low latency** — vsync off, or vsync with at most one frame waiting; a frame-time graph on F3.

### Play

- **Controllers** — any controller SDL3 knows (Xbox, PlayStation, Switch and others), up to four, with rumble (its strength set in the menu) and a stick dead zone of your choice, each control's button, trigger or stick direction chosen in the menu's Controls page; Windows' XInput is read directly when SDL sees none.
- **Keyboard** — plays controller 1, with keys rebound in the menu.
- **Sound** — 5.1 surround or stereo, on the sound device you choose; muted while another window is in front, if you like.
- **Windows, Linux, Raspberry Pi, macOS and iPad** — downloads with a launcher that builds the game from your copy; the Mac app also builds and installs it on an iPad.

## Status

Plays from the attract sequence and save-slot menu through Chapter 1's story and first fight into the mansion, with sound, controllers and saves.

| Part | State |
|---|---|
| XBE loader | ✅ headers, certificate, sections, libraries, kernel thunks, flat image |
| x86 decoder (Zydis) | ✅ agrees with LLVM on every reachable instruction |
| Function discovery and CFG | ✅ 8,830 functions, 556 jump tables; `qilin coverage`: 0 unknown bytes in lifted code |
| Lifter → C++ | ✅ 7,714 functions (game, Rare libraries, C runtime, XAPI, XACT, XGraphics, D3DX); differential test: 0 mismatches |
| Kernel and runtime | 🔨 native kernel, file system over the extracted disc and a data folder, guest threads; see `docs/runtime.md` |
| Graphics | 🔨 Direct3D 8 on Vulkan 1.3, shaders as generated SPIR-V, SMAA, FSR 1, FSR 3, texture packs and dumps (`textures/` in the data folder); see `docs/graphics.md` |
| Audio | 🔨 DirectSound over a software mixer, XACT lifted on top, out through SDL3; see `docs/audio.md` |
| Input | 🔨 controllers and keyboard through SDL3, settings menu (F1); see `docs/input.md` |

The latest checks are in [the 0.48.2 validation record](docs/validation-0.48.2.md).

## Playing

### Downloads

Each release on the [Releases page](https://github.com/Qilin1066/GBTGhoulies--QilinRecomp/releases) has a download for each system:

| System | Download | Then |
|---|---|---|
| Windows 10 or 11, 64-bit | `GBTGhoulies--QilinRecomp-<version>-windows-x64.zip` | unzip it, double-click **Play Grabbed by the Ghoulies.exe** |
| Linux x86-64 (glibc 2.35 or later) | `GBTGhoulies--QilinRecomp-<version>-linux-x86_64.tar.gz` | unpack it, double-click **Play Grabbed by the Ghoulies** |
| Linux ARM64: Raspberry Pi 4 or 5 (64-bit Raspberry Pi OS) | `GBTGhoulies--QilinRecomp-<version>-linux-arm64.tar.gz` | the same |
| macOS 14.5 or later, Apple silicon or Intel | `GBTGhoulies--QilinRecomp-<version>-macos.dmg` | drag the app onto Applications and open it; the first time, Privacy & Security's **Open Anyway** |
| Android 13 or newer, ARM64, Vulkan 1.3 | `GBTGhoulies--QilinRecomp-<version>-android.apk` | install it, choose your disc folder, tap **Build game** (**On Android**, below) |

Then choose the folder you extracted your disc into (the one holding `default.xbe`), or on Windows the disc image itself (`.iso` or `.xiso`, extracted once into the launcher's data folder), or drag either onto the window: it says straight away if it's another game or another release. The first start builds the game from it on your computer, in a few minutes (longer on a Raspberry Pi); after that, **Play** starts it. Each download's `README.txt` has the details, the controls and where saves go. Windows and Linux bring their own compiler (LLVM-MinGW, zig); a Mac uses Apple's command line tools, which the app offers to install. A graphics driver with Vulkan 1.3 is needed everywhere (on a Pi, Raspberry Pi OS Trixie or later). The game's code is built from your copy and never distributed. The launcher is the one all the QilinRecomp projects share (`tools/player-kit/launcher`, from ToyCommander--QilinRecomp); `docs/platforms.md` describes the downloads.

On a Mac with Xcode, the app can also build the game for an iPad and install it there (**Play on iPad**, with your Apple ID; it copies your disc folder across), as Toy Commander--QilinRecomp's does: [docs/platforms.md](docs/platforms.md). The game needs a controller there.

### On Android

Each release has an Android app, `GBTGhoulies--QilinRecomp-<version>-android.apk`, that builds the game on the phone or tablet itself from your own disc: no PC is needed. It needs Android 13 or newer on ARM64 with a Vulkan 1.3 driver, and a game controller to play. Copy the APK to the device and open it to install it (Android asks you to allow installs from the app you opened it with). In the app (Grabbed by the Ghoulies), choose the folder you extracted your USA disc into (the one holding `default.xbe`); it is copied into the app and checked. Then **Build game** recompiles and compiles it there, which takes a while on a phone, and **Play** starts it. The app is signed with the project's own key, the same for every release, so each new version installs over the last and keeps your build's files. The earlier preview APK (`android-on-device-preview`) was signed differently: uninstall it before installing this one. CI builds the APK and runs its on-device toolchain in an Android emulator before each release (`.github/workflows/android-apk.yml`); like the other downloads it holds none of the game's code.

### From the source on Windows

With Visual Studio 2022 (17.10 or newer) or Visual Studio 2026, with "Desktop development with C++", and Git installed, in the project's folder:

- **`Play Ghoulies.bat`** starts the game. The first time it builds it (10 to 40 minutes), asking for your extracted disc folder, which `qilin identify` checks before anything is built from it (another game, another release or a changed `default.xbe` is named, and the folder asked for again). If that folder has moved, it asks for it again.
- **`Update Ghoulies.bat`** pulls the latest code, rebuilds what changed and starts the game.

Both run `tools/build-ghoulies.ps1`. Messages go to `build-game\run.log` and `build-game\run-errors.log`. Close the game before updating: a running game can't be rebuilt.

### Linux and macOS

After [building](#building), lift the game and build `qilin_run` from it:

```sh
build/qilin lift path/to/default.xbe --out gen
cmake -S . -B build -DQILIN_GEN_DIR=$PWD/gen
cmake --build build --parallel --target qilin_run
build/qilin_run path/to/default.xbe
```

## Building

The whole project (recompiler, runtime and generated code) is C++23. You need CMake 3.25 or later and one of:

| Compiler | Minimum | Notes |
|---|---|---|
| GCC | 14 | Debian 13 / Raspberry Pi OS (Trixie) and Ubuntu 24.04 (`g++-14`) have it |
| Clang | 19 | Older Clang can't use libstdc++'s `std::expected` |
| Apple Clang | Xcode 16 | |
| MSVC | Visual Studio 2022 17.10 | |

The one other dependency is **SDL3**: an installed SDL3 3.2 or later, or else CMake downloads SDL 3.4.20 (SHA-256 checked) once and builds it static. On Linux, SDL needs these development headers for a window and sound (Debian, Ubuntu, Raspberry Pi OS):

```sh
sudo apt install libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev libxi-dev libxss-dev libxtst-dev \
    libwayland-dev libxkbcommon-dev wayland-protocols libdecor-0-dev libegl-dev \
    libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev
```

Windows and macOS need nothing more.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Options: `-DQILIN_GEN_DIR=<dir>` builds `qilin_run` from lifted code; `-DQILIN_SANITIZE=address,undefined` (or `thread`) instruments the runtime's own code, not the generated code (`LSAN_OPTIONS=suppressions=tools/lsan.supp` hides graphics-driver leaks); `-DQILIN_CHECKED_MEMORY=ON` bounds-checks every guest memory access.

CI builds and tests with warnings as errors on Linux x64 (GCC 14 and Clang 19), Linux ARM64 (GCC 14), macOS ARM64 and x64 (the runtime built for macOS 10.15) and Windows x64 (MSVC).

## Using it

```sh
build/qilin info     path/to/default.xbe [--json out.json]  # header, sections, XDK libraries, kernel imports
build/qilin cfg      path/to/default.xbe [--json cfg.json]  # function discovery and control flow
build/qilin insns    path/to/default.xbe [--linear] [-o listing.txt]
build/qilin suspects path/to/default.xbe                    # kept functions with problems, for review
build/qilin coverage path/to/default.xbe [--list]           # every byte: code, table, padding or unknown (exit 3 if lifted code has unknown bytes)
build/qilin lift     path/to/default.xbe --out gen/ [--range lo-hi] [--only addr]  # lift to C++ (gen/ is gitignored: never commit it)
build/qilin image    path/to/default.xbe out.bin            # the flat memory image
build/qilin --version
build/qilin_run      path/to/default.xbe [--game-dir DIR] [--data-dir DIR] [--ram-mb N] [--dump-frames DIR [--dump-every N]]
                     [--dump-audio FILE.wav] [--frames N] [--press SCRIPT] [--press-port N SCRIPT] [--virtual-time] [--gpu N]
                     [--audio-channels 2|6] [--headless] [--fullscreen] [--mute] [--any-build]
```

`--game-dir` is the extracted disc (default: `default.xbe`'s folder), `--data-dir` the saves and caches; `docs/runtime.md` covers every option. Code that compiles lifted C++ must link the `qilin_runtime` CMake target (or pass `-ffp-contract=off`): SSE results are only bit-exact without fused multiply-add.

### Full check against your copy of the game

```sh
tools/check/check_xbe.sh path/to/default.xbe
```

Runs the unit tests, the CFG pass, the decoder check and the differential test. Needs Python 3, `libLLVM` (Debian/Ubuntu: `apt install libllvm18`) and `pip install unicorn mpmath`; `CXX` names the C++23 compiler.

### Decoder check

- **Strict on every reachable instruction:** same length and same mnemonic.
- **Strict on a linear sweep of every code section too**, except for three classes it reports instead of failing, because they only occur in data bytes:
  - encodings LLVM's decoder doesn't accept, such as `int1`, `SAL /6` or `bound`;
  - LLVM returning a lone prefix byte;
  - encodings no Pentium III can run, such as `mov cs` or EVEX.

### Differential test

`tools/difftest/difftest.py` runs each lifted function, call trees included, against the original x86 in Unicorn, built at `-O2` with warnings as errors. `--sanitize` adds UndefinedBehaviorSanitizer; `--variants 4` adds two float-heavy heap images to expose rounding differences.

### x87 checks

`tools/check/x87/rounding.py` checks precision-controlled arithmetic against exact rationals; `transcendental.py` checks `fsin`, `fcos`, `fptan`, `fpatan` and `fyl2x` against mpmath.

### On Windows

The differential test and the x87 checks run with Zig's C++ compiler (`pip install ziglang unicorn mpmath`):

```sh
python tools/difftest/difftest.py --qilin C:/full/path/qilin.exe --xbe default.xbe --cxx "C:/full/path/zig.exe c++" --jobs 4
python tools/check/x87/rounding.py 7 "C:/full/path/zig.exe c++"
python tools/check/x87/transcendental.py --cxx "C:/full/path/zig.exe c++"
```

Each difftest worker takes a few hundred MB, so keep `--jobs` low.

## Layout

| Path | What |
|---|---|
| `recomp/src/` | Recompiler core: `xbe` loader, `decoder` (Zydis wrapper), `cfg` (function discovery and control flow), `lifter` (x86 → C++), `main` (CLI) |
| `recomp/tests/` | Unit tests on a synthetic in-memory XBE, so they need no game files |
| `recomp/runtime/` | Runtime headers the generated C++ includes (guest memory, flag and float helpers, x87 maths) |
| `recomp/runtime/host/` | `qilin_run`, the replacement registry, the guest heap and the replacements (kernel, file system, Direct3D, DirectSound, XInput) |
| `recomp/runtime/gfx/` | The renderer: Vulkan 1.3, loaded at run time |
| `recomp/runtime/platform/` | The window, controllers and sound output, through SDL3 |
| `recomp/runtime/audio/` | The audio engine: voices (PCM, Xbox ADPCM) and the 48 kHz mixer |
| `recomp/runtime/ui/` | The settings menu (Dear ImGui) |
| `tools/analysis/` | The Python analysis prototype (LLVM via ctypes), the reference the C++ port is checked against |
| `tools/check/` | The LLVM decoder cross-check, the x87 checks, the C++ exception-handling report and the full local check script |
| `tools/difftest/` | Differential test: lifted C++ against the original x86 under Unicorn |
| `tools/gen/` | Generators for committed sources: SPIR-V for FSR, FSR 3's motion vectors, SMAA and depth packing, the kernel export list, the XDK symbol names |
| `tools/player-kit/` | The downloads (Windows, Linux, macOS): packaging, their checks and READMEs, and the launcher (`launcher/`, shared with the other QilinRecomp projects) |
| `tools/build-ghoulies.ps1` | The source build and launcher behind `Play Ghoulies.bat` and `Update Ghoulies.bat` |
| `third_party/` | Vendored dependencies; see `third_party/README.md` |
| `docs/` | Design notes, analysis and validation records |

## Versions and changes

Releases are tagged `vX.Y.Z` on GitHub, and every release is recorded in [`CHANGELOG.md`](CHANGELOG.md). The version lives in one place, `project(... VERSION ...)` in `CMakeLists.txt`, and `qilin --version` prints it. A minor bump (0.**x**) marks a milestone and a patch bump (0.x.**y**) a fix. 1.0.0 will be the first build that plays the whole game.

## Licence

All rights reserved. No license is granted for this project's own code or documentation. Previously released versions remain subject to the licenses under which they were distributed. Versions before 2026-11-21 were released under MIT, and those copies stay under MIT. The vendored code in `third_party/` keeps its own licences, listed in `third_party/README.md`: Zydis and Zycore, Dear ImGui, FSR 1, the FidelityFX SDK's FSR 3, SMAA and volk (MIT), XbSymbolDatabase (its library MIT, its signature database ODbL-1.0; compiled into `qilin`), the Vulkan headers (Apache-2.0 or MIT) and nxdk's kernel export list (CC0-1.0). SDL3, fetched by CMake at build time, keeps its zlib licence.

The game itself is Microsoft's and Rare's and is not covered by anything here: you need your own copy, and nothing built from it may be shared.

## Design targets

- **Efficiency and reliability come first.** Every choice is judged by whether it makes the game cheaper to run on low-end hardware, and whether it fails loudly instead of misbehaving quietly. A Raspberry Pi 4-class board is the reference for typical low-end hardware.
- **Static recompilation, x86 → C++, compiled ahead of time.** No interpreter and no JIT. Hand-written C++ can override any lifted function.
- **Vulkan 1.3 only.** D3D8 is translated at API level to a small baseline (1.3 core plus what the Pi 4's driver offers), so one render path runs everywhere. macOS runs through MoltenVK.
- **The kernel and XDK libraries are replaced natively**, not recompiled: D3D8, DSOUND, XPP, WMADEC and Bink. The C runtime, XAPI, XACT and XGraphics are lifted with the game, for exact behaviour, over a native kernel.
- **Ground truth is xemu** running the original game.

See [`docs/`](docs/) for the roadmap and the analysis notes.
