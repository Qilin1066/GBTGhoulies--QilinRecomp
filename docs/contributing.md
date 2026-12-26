# Changing something

A path from a fresh clone to a change that CI accepts. [README.md](../README.md#building) has what to install. No disc is needed for anything here but the last section.

1. **Configure and build once:** `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DQILIN_WERROR=ON`, then `cmake --build build --config Release --parallel 4`. The first time also downloads SDL (on Windows 7-Zip's source too).
2. **Change something.** Only what depends on it is compiled again.
3. **Check it:** `python3 tools/check/changed.py` compiles the files you changed with CI's warnings as errors and names the tests that answer for them; `--run` builds and runs those. `--list` only says what it would do.
4. **Before a pull request:** `ctest --test-dir build -C Release --output-on-failure` runs everything. Tests that need a graphics driver with Vulkan 1.3, or an Android SDK, say *Skipped* without one.

CI compiles with GCC 14, Clang 19, Apple's Clang and Visual Studio, warnings as errors. Visual Studio accepts things the others don't; on a Windows PC, `pip install ziglang` and `python tools/check/changed.py --target x86_64-linux-gnu` show most of them before a push.

## What to change with what

| You change | Also needed | The test |
|---|---|---|
| **A word in the settings menu** (`recomp/runtime/ui/menu.cpp`) | its four translations in `ui/menu_phrases.inc` (`ui/menu_phrases_shared.inc` has those of other projects too: change it in all of them), with the letters the font has (Latin-1) | `qilin_settings_tests` (each has its translations), `qilin_menu_words_test` (each fits) |
| **A word in the launcher** (`tools/player-kit/launcher`) | its translations in `launcher_phrases.inc` | `qilin_launcher_test` |
| **A setting** (`recomp/runtime/platform/settings.*`) | reading, writing and its default; a line in [settings-menu.md](settings-menu.md) | `qilin_settings_tests` |
| **A hook on one of the game's functions** | its address in a `k…Hooks` list of `recomp/src/game.hpp`, and what it does in a `…_begin` and `…_end` in `recomp/runtime/host/`; players' next start compiles the changed files again | `qilin_hooks_check` (every place has it), and that file's own tests |
| **What `qilin lift` writes, or `guest.hpp`** | the full check below, against the game | `qilin_tests`, `qilin_lifted_tests` (lifted code compiled and run) |
| **A shader or the renderer** | | `qilin_gfx_format_tests` (no GPU needed), `qilin_gfx_tests` |
| **A script** | | `qilin_shell_syntax_test`, `qilin_powershell_syntax_test` (they parse, no more) |

## Rules that aren't obvious

- **Nothing from the game** goes into the repository: no disc files, no `default.xbe`, no lifted code, no screenshots of its data. `.gitignore` covers the usual names and CI looks for tracked ones.
- **Tests make their own folder** (`recomp/tests/temp_folder.hpp`) and take it away; a check prints `file:line: CHECK failed: …`, which GitHub shows on the line itself.
- **The game's speed** depends on `guest.hpp`: compare the machine code of a few lifted files before and after, not only the results.

## With your own copy of the game

`tools/check/check_xbe.sh path/to/default.xbe` compares the lifted code with the original instructions ([README.md](../README.md#full-check-against-your-copy-of-the-game)). `sh tools/build-ghoulies.sh <disc>` or `Play Ghoulies.bat` builds and starts the game itself.
