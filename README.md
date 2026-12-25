# GBTGhoulies--QilinRecomp

**Plays on Windows, macOS, Linux, Android and iPad / iPhone (iOS).** The Mac download installs it on your iPad or iPhone. To play: [the download for your system](#downloads).

A static recompilation of **Grabbed by the Ghoulies** (Rare / Microsoft Game Studios, original Xbox, 2003) into portable C++23 with a Vulkan 1.3 renderer, for 64-bit Windows, Linux and macOS on x86-64 or ARM64. Any GPU with a Vulkan 1.3 driver is in scope, down to the Raspberry Pi 4 (Mesa 24.3+). Macs run it through MoltenVK: the download needs macOS 14.5 or later (the game is compiled on your Mac with Apple's Command Line Tools, which need it); built from source, the game itself runs from macOS 10.15.

> **No game data is included, and none ever will be.** You need your own copy of the game: the USA, Europe/Australia (PAL), or Japan/Asia release (MS-083), as an Xbox disc image or extracted to a folder holding `default.xbe` and the disc files. You point the game at it the first time you play.

## Your disc

The Japan/Asia release has its own runtime layout and language list, and the Comfort and Extras pages' settings don't work with it.

**Releases** (`recomp/src/build.hpp`, `kBuilds`):

| Release | Title ID | Certificate regions | `default.xbe` | This port |
|---|---|---|---|---|
| **USA**, `MS-083` | `4D530053` | 1 (North America) | built 24 September 2003, SHA-256 `a2a5bbe51ecc11392612bad30ee4238b796d4d0ed7262e7d23dc4120388294b1` | ✅ supported (pinned by its SHA-256) |
| **Europe, Australia (PAL)**, `MS-083` | `4D530053` | 4 (the rest of the world) | built 24 September 2003, SHA-256 `d4dbd77b4c15560ac907493926f49ad1e6391d595b0dbc8f978a4f258fd23249` | ✅ supported (pinned by its SHA-256) |
| **Japan, Asia**, `MS-083` | `4D530053` | 2 (Japan) | built 18 November 2003, SHA-256 `ca63ba526a1a41823bbabbf6bc4c3cced1f3b67ad45c70b27805632bba052d17` | ✅ supported (pinned by its SHA-256) |

An unchecked release is recognised by its certificate (title ID and game regions), but it can't be built yet: the runtime needs its code addresses and data layout verified (`recomp/src/game.hpp`, `kRuntimePinned`). `qilin identify` names it as such, with its `default.xbe`'s SHA-256, timestamp, title ID and regions (exit 3, `"build"` and `"checked": false` in its JSON); `qilin lift` goes as far as it can and lists what it found and what is missing. Each supported release is checked against its own `default.xbe` hash. `qilin_run` runs only the `default.xbe` the game was built from (the SHA-256 the lift records in `gen/build.cpp`).

**Please report another release:** open an issue with what the launcher or `qilin identify <folder> --json` says (its SHA-256, timestamp, title ID and regions), and if you build from source, the end of what `qilin lift <folder>/default.xbe --out gen` prints. That is what's needed to describe and pin it.

**Saves:** the game's saves are kept by the certificate's title ID (`partition1/UDATA/4d530053/` in the data folder), so a release with the same title ID uses the same save folder as the USA one. Whether it accepts the USA release's saves depends on its certificate's signature key, which the game signs its saves with: save transfer between releases is untested. A release with another key would take the USA saves for damaged ones, so back the folder up before trying one.

**What to choose:** select your Xbox disc image (`.iso` or `.xiso`), its extracted folder, or the `default.xbe` in that folder. The folder contains `default.xbe` and the `bundles`, `demand` and `xwavebank` folders. An image split into several files (`NAME.1.iso`, `NAME.2.iso` and so on, side by side) is read too on a computer: choose the first one. Images are extracted once on your computer or device.

**Make one from your own console:** dump your own disc (this repository has no dumping guide); [`docs/platforms.md`](docs/platforms.md#what-the-player-gives-it) says what the downloads take.

**Languages.** The Japan/Asia disc offers English, Japanese, Korean and Chinese. The USA and PAL discs offer English, French, German, Italian and Spanish. The first start takes your computer's language if the disc has it, English otherwise; the settings menu (Game page) shows the languages on the release you built.

**Comfort.** The settings menu's Comfort page can slow the game down, soften hits and the camera's shakes, steady flickering lights, give more time for the scary scenes' buttons (or press them), hold instead of shake, skip the book's story pages, run the rooms' cutscenes fast while Start is held, and more. It can also read the menu and the game's messages aloud (F2; Windows, macOS, and Linux with speech-dispatcher), and show or rumble what would only be heard. The menu's How to play page explains the controls and the signs of a room's challenge. Until you change something there, the game plays as on the console. These settings, the Extras page and some of the others (the menu says which) work with the USA and PAL discs only, not with the Japan/Asia one. When something goes wrong: [troubleshooting](docs/troubleshooting.md).

**Check your dump.** Run `qilin identify <folder> --json` to see its region, version and support status. The launcher runs the same check when you choose the disc. For an unrecognized revision, the output includes the executable's SHA-256 and certificate details.

## Features

The settings are in the game's own menu (F1 or Esc; on a controller, Back and Start together).

In F1, tick **Original** to compare the original picture with your current display settings. Untick it to restore your settings.

### Picture

- **Widescreen and ultrawide** — 4:3, 16:10, 16:9, 21:9 and 32:9, or the screen's own shape; the cameras see more at the sides rather than stretching.
- **HUD placement** — on screens wider than 4:3 the HUD sits at the screen's edges, in the middle 4:3 or stretched as the game draws it; or moved in from the screen's edges, each corner of it together, by insets you choose (Custom, 0–25%).
- **Higher render resolution** — 1× to 4× the original 480 lines, or matched to the window's size.
- **SMAA, AMD FSR 1 and FSR 3** — SMAA anti-aliasing, FSR 1 upscaling with adjustable sharpness, and FSR 3's temporal anti-aliasing and upscaling of the 3D scene (the HUD drawn whole after it).
- **Anisotropic filtering** — up to whatever the graphics card offers, for sharper textures at an angle.
- **Shadows** — the characters' shadows on the floor finer, softer, lighter, drawn farther away, faded out with distance or for more characters at once, and still beside candles if you like; one press in the menu sets them as the console drew them.
- **CRT look** — optional scanlines and phosphor stripes, besides sharp whole-multiple scaling, fit or fill.
- **Texture packs** — replacement textures (PNG or DDS) loaded from the data folder, and the game's own textures saved out to make them: [the guide](docs/texture-packs.md).
- **Mods** — folders of files that stand in for the disc's (texts, sounds, movies, models, whole scenes), turned on and ordered in the menu; the disc itself is never changed: [the guide](docs/mods.md).

### Performance

- **Higher frame rates** — 30 (the original), 60, the display's refresh rate or unlimited, with the game moving by real time at any of them.
- **Low latency** — vsync off, or vsync with at most one frame waiting; a setting for the shortest delay on top; a frame-time graph on F3.

### Play

- **Controllers** — any controller SDL3 knows (Xbox, PlayStation, Switch and others), up to four, with rumble (its strength set in the menu) and a stick dead zone of your choice, each control's button, trigger or stick direction chosen in the menu's Controls page (paddles and touchpads too), the sticks' and triggers' response shown live, buttons that stay on or repeat for hands that can't hold or hammer them, a layout of its own for a kind of controller, several controllers playing as one, one-handed play, and the gyroscope as a stick if you like; Windows' XInput is read directly when SDL sees none.
- **Keyboard and mouse** — play controller 1, with keys and mouse buttons rebound in the menu, ready-made layouts (one without a number pad), and the mouse as the right stick if you like.
- **While playing** — start the scene you are in again (F6 twice), stop the game to move the camera and take pictures (F8), or time each scene and keep your best; all on the menu's Extras page, with goals to reach, the bonus books found and a clock for a whole run, and your saves stay as the game writes them.
- **The settings menu** — in English, German, French, Spanish or Italian, with a search, an explanation of each setting and what it costs, text in the size you need, a high contrast look, profiles, and an undo.
- **On-screen controls** — on Android, the sticks and buttons drawn over the game when no controller is connected: put each where your thumbs want it, as large and as clear as you like.
- **Sound** — 5.1 surround or stereo, on the sound device you choose; muted while another window is in front, if you like.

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
| Input | 🔨 controllers and keyboard through SDL3, settings menu (F1); see `docs/input.md` and `docs/settings-menu.md` |

CI builds and tests every push. The last release checked in full against the game has its record in [docs/validation-0.48.2.md](docs/validation-0.48.2.md).

## Playing

### Downloads

Each release on the [Releases page](https://github.com/Qilin1066/GBTGhoulies--QilinRecomp/releases) has a download for each system:

| System | Download | Then |
|---|---|---|
| Windows 10 or 11, 64-bit | `GBTGhoulies--QilinRecomp-<version>-windows-x64.zip` | unzip it, double-click **Play Grabbed by the Ghoulies.exe**; if Windows says it protected your PC (the download isn't signed): **More info**, **Run anyway** |
| Steam Deck, or Linux x86-64 (glibc 2.35 or later) | `GBTGhoulies--QilinRecomp-<version>-linux-x86_64.tar.gz` | unpack it, double-click **Play Grabbed by the Ghoulies** (on a Steam Deck in desktop mode: its `README.txt` has the steps) |
| Linux ARM64: Raspberry Pi 4 or 5 (64-bit Raspberry Pi OS) | `GBTGhoulies--QilinRecomp-<version>-linux-arm64.tar.gz` | the same |
| macOS 14.5 or later, Apple silicon or Intel | `GBTGhoulies--QilinRecomp-<version>-macos.dmg` | drag the app onto Applications and open it; the first time macOS stops it: **Done**, then System Settings, Privacy & Security, **Open Anyway** |
| Android 13 or newer, ARM64, Vulkan 1.3 | `GBTGhoulies--QilinRecomp-<version>-android.apk` | install it and choose your disc image or folder; the game is then built by itself ([On Android](#on-android)) |

Choose an Xbox disc image or its extracted folder, or drag either onto the window. The first start builds the game from it on your computer, in a few minutes (longer on a Raspberry Pi); after that, **Play** starts it. Building takes about 2 GB of free space, and a disc image, which is unpacked, about 3 GB more. The launcher speaks the same five languages as the settings menu: your system's, or the one chosen under **More**. Each download's `README.txt` has the details, the controls and where saves go. Windows and Linux bring their own compiler; a Mac uses Apple's, which the app offers to install. A graphics driver with Vulkan 1.3 is needed everywhere (on a Pi, Raspberry Pi OS Trixie or later). How the downloads work: [docs/platforms.md](docs/platforms.md).

On a Mac with Xcode, the app can also build the game for an iPad or iPhone (iOS 16 or newer) and install it there: **Play on iPad**, once the game is built for the Mac. It needs your Apple ID, copies your disc across and says what is missing; with a free Apple ID the game has to be installed again every seven days. Without a controller or a keyboard, the sticks and buttons are drawn on the screen.

### On Android

The Android app builds the game on the phone, tablet or handheld itself from your own disc: no PC is needed. It needs Android 13 or newer on ARM64 with a Vulkan 1.3 driver, and about 4 GB free while it sets up, or 1 GB if it plays your disc image from where it is.

1. **Install it.** Copy the APK to the device and open it; Android asks you to allow installs from the app you opened it with. (The earlier preview APK, `android-on-device-preview`, was signed differently: uninstall it first.)
2. **Choose your disc:** its image (`.iso` or `.xiso`), or the folder you extracted it into (the one holding `default.xbe`, or the folder above it), on the device or a USB drive. A disc image can also be opened with the app, or shared to it, from a file manager. The app checks that it is the right disc, then copies it (**Disc kept on**, where the device has a memory card or another drive, says where to, and moves the copy there is); you can delete your own copy from the device afterwards. An image on the device itself can also be played where it is, which saves the second copy: keep the file then.
3. **Wait while it is built.** That begins by itself once the disc is copied (with a low battery, tap **Build game** when you are ready) and takes a while the first time. Plug the device in; you can turn the screen off or use other apps, and a notification shows how far it is. A build that is stopped, or that Android ends, goes on later from the files it had compiled, and after an update of the app only what changed is compiled.
4. **Tap Play.** Controllers and keyboards work as soon as they are connected. Without one, the sticks and buttons are drawn on the screen: the eye hides them, and **Menu** (or Android's Back) opens the settings. **On-screen controls** in the app says when they are shown, and **Arrange the on-screen controls** (in the settings' Controls page too) moves each of them, sizes it, hides it, and sets how clear they are. On Android TV a controller or a keyboard is needed; the app's own screens work with the remote. The game pauses for a call and when the headphones are unplugged.

**Saves** are in the app, and uninstalling it deletes them unless you tick Android's offer to keep its data: **Back up saves and settings** writes them to a file you keep, and **Restore a backup** brings them back, on another device too. The game's folder (saves, `ghoulies.ini`, `textures/`, the log) is also in Android's Files app under the game's name. **Free up storage** deletes the build's files, or the copy of the disc.

**If something goes wrong,** the app says what it can about it; **Save troubleshooting log** writes one file with the build's and the game's logs and the device's details, for a report. An update installs over the last version and keeps your build's files and saves.

CI builds the APK and runs its on-device toolchain in an Android emulator before each release (`.github/workflows/android-apk.yml`); like the other downloads it holds none of the game's code.

### From the source on Windows

With Visual Studio 2022 (17.10 or newer) or Visual Studio 2026, with "Desktop development with C++", and Git installed, in the project's folder:

- **`Play Ghoulies.bat`** starts the game. The first time it builds it (10 to 40 minutes), asking for your disc image (`.iso` or `.xiso`), which it extracts once to `build-game\disc`, or the `default.xbe` in your extracted disc. You can also drop the image or the folder on `Play Ghoulies.bat`. `qilin identify` checks it before anything is built from it (another game, another release or a changed `default.xbe` is named, and the disc asked for again). If the folder has moved, it asks for it again.
- **`Update Ghoulies.bat`** pulls the latest code, says what is new, rebuilds what changed and starts the game.

Both run `tools/build-ghoulies.ps1`. The build's messages are kept in `build-game\build.log`, the game's in `build-game\run.log` and `build-game\run-errors.log` (the time before's beside them, as `.previous`). Close the game before updating: a running game can't be rebuilt. The computer stays awake while it builds, and other programs come first.

If a build stops:

- **The first errors and, where it's known, what to do** are at the end of the window. Starting it again goes on from the files already compiled.
- **Out of memory:** the build picks how many files to compile at once by the processor and the computer's memory (500 MB each). `cmake -S . -B build-game -DQILIN_MSVC_MP=2` sets fewer.
- **Visual Studio missing:** `winget install Microsoft.VisualStudio.2022.Community --override "--wait --passive --add Microsoft.VisualStudio.Workload.NativeDesktop --includeRecommended"` installs what is needed.
- **Nothing helps:** `powershell -ExecutionPolicy Bypass -File tools\build-ghoulies.ps1 -Clean` throws away what was built and builds it anew; the disc and your saves stay.

### From the source on Linux and macOS

With the compiler and packages of [Building](#building):

```sh
sh tools/build-ghoulies.sh path/to/disc.iso --play   # or the extracted folder; the first time only
sh tools/build-ghoulies.sh --pull --play             # later: the latest code, rebuilt and started
```

It compiles as many files at once as the processor and the free memory allow (`--jobs N` says otherwise), and goes on where it was after a stop. By hand, after building, lift the game and build `qilin_run` from it:

```sh
build/qilin lift path/to/default.xbe --out gen
cmake -S . -B build -DQILIN_GEN_DIR=$PWD/gen
cmake --build build --config Release --parallel 4 --target qilin_run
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

The one library to have is **SDL3**: an installed SDL3 3.2 or later, or else CMake downloads SDL 3.4.20 once and builds it static. On Windows it also downloads 7-Zip's source, for the launcher (both SHA-256 checked). On Linux, the tools and the development headers SDL needs for a window and sound (Debian 13, Ubuntu 24.04, Raspberry Pi OS Trixie):

```sh
sudo apt install git cmake g++-14 python3 \
    libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev libxi-dev libxss-dev libxtst-dev \
    libwayland-dev libxkbcommon-dev wayland-protocols libdecor-0-dev libegl-dev \
    libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev
```

Windows needs nothing more; macOS CMake (`brew install cmake`) and Apple's command line tools (`xcode-select --install`). Where `c++` is an older GCC (Ubuntu 24.04's is 13), add `-DCMAKE_C_COMPILER=gcc-14 -DCMAKE_CXX_COMPILER=g++-14` to the first command below.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel 4    # how many files at once: up to the processor's threads, about 1 GB of memory each
ctest --test-dir build -C Release --output-on-failure
```

Changing something? [docs/contributing.md](docs/contributing.md) says which check answers which change, and how to run only that.

Options: `-DQILIN_GEN_DIR=<dir>` builds `qilin_run` from lifted code; `-DQILIN_SANITIZE=address,undefined` (or `thread`) instruments the runtime's own code, not the generated code (`LSAN_OPTIONS=suppressions=tools/lsan.supp` hides graphics-driver leaks); `-DQILIN_CHECKED_MEMORY=ON` bounds-checks every guest memory access.

CI also compiles lifted code, from a small made-up XBE (`qilin_lifted_tests`), and the Android and iPad runtimes. It builds and tests with warnings as errors on Linux x64 (GCC 14 and Clang 19), Linux ARM64 (GCC 14), macOS ARM64 and x64 (the runtime built for macOS 10.15) and Windows x64 (MSVC).

## Using it

```sh
build/qilin info     path/to/default.xbe [--json out.json]  # header, sections, XDK libraries, kernel imports
build/qilin cfg      path/to/default.xbe [--json cfg.json]  # function discovery and control flow
build/qilin insns    path/to/default.xbe [--linear] [-o listing.txt]
build/qilin suspects path/to/default.xbe                    # kept functions with problems, for review
build/qilin coverage path/to/default.xbe [--list]           # every byte: code, table, padding or unknown (exit 3 if lifted code has unknown bytes)
build/qilin lift     path/to/default.xbe --out gen/ [--range lo-hi] [--only addr[,addr...]]  # lift to C++ (gen/ is gitignored: never commit it)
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
| `tools/build-ghoulies.sh` | The same build for Linux and macOS |
| `third_party/` | Vendored dependencies; see `third_party/README.md` |
| `docs/` | Design notes, analysis and validation records |

## Versions and changes

Releases are tagged `vX.Y.Z` on GitHub, and every release is recorded in [`CHANGELOG.md`](CHANGELOG.md). The version lives in one place, `project(... VERSION ...)` in `CMakeLists.txt`, and `qilin --version` prints it. A minor bump (0.**x**) marks a milestone and a patch bump (0.x.**y**) a fix. 1.0.0 will be the first build that plays the whole game.

## Licence

All rights reserved. No licence is granted for this project's own code or documentation: nobody may use, copy, change or distribute it without the owner's explicit written permission ([LICENSE](LICENSE)). Previously released versions remain subject to the licenses under which they were distributed. Versions before 2026-11-21 were released under MIT, and those copies stay under MIT. The vendored code in `third_party/` keeps its own licences, listed in `third_party/README.md`: Zydis and Zycore, Dear ImGui, FSR 1, the FidelityFX SDK's FSR 3, SMAA and volk (MIT), XbSymbolDatabase (its library MIT, its signature database ODbL-1.0; compiled into `qilin`), the Vulkan headers (Apache-2.0 or MIT) and nxdk's kernel export list (CC0-1.0). SDL3, fetched by CMake at build time, keeps its zlib licence.

The game itself is Microsoft's and Rare's and is not covered by anything here: you need your own copy, and nothing built from it may be shared.

## Design targets

- **Efficiency and reliability come first.** Every choice is judged by whether it makes the game cheaper to run on low-end hardware, and whether it fails loudly instead of misbehaving quietly. A Raspberry Pi 4-class board is the reference for typical low-end hardware.
- **Static recompilation, x86 → C++, compiled ahead of time.** No interpreter and no JIT. Hand-written C++ can override any lifted function.
- **Vulkan 1.3 only.** D3D8 is translated at API level to a small baseline (1.3 core plus what the Pi 4's driver offers), so one render path runs everywhere. macOS runs through MoltenVK.
- **The kernel and XDK libraries are replaced natively**, not recompiled: D3D8, DSOUND, XPP, WMADEC and Bink. The C runtime, XAPI, XACT and XGraphics are lifted with the game, for exact behaviour, over a native kernel.
- **Ground truth is xemu** running the original game.

See [`docs/`](docs/) for the roadmap and the analysis notes. Before changing anything, read [docs/shared-lessons.md](docs/shared-lessons.md): how faults are found, how improvements are judged, and what each fault taught, for all 18 sister ports.
