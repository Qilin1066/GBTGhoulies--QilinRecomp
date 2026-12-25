#!/usr/bin/env python3
"""Compiles what you changed as CI would, and says which tests answer for it.

    python3 tools/check/changed.py [--build build] [--since REV] [--target T] [--list] [--run]

The C++ files changed since REV (default: the last commit; new files too), and
those that include a changed header themselves, are compiled one by one with
CI's warnings as errors. Nothing is linked and nothing is run unless --run is
given, which builds the tests concerned in --build and runs only them.

The compiler is $CXX, `c++` or, where there is neither or --target is given,
Python's zig package (pip install ziglang): with --target x86_64-linux-gnu a
Windows PC gets the errors Clang on Linux gives, which Visual Studio doesn't.
SDL's headers come from the --build folder (configured at least once).
"""
import argparse
import os
import pathlib
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
FLAGS = ["-std=c++23", "-c", "-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Werror", "-ffp-contract=off",
         # What CMakeLists.txt and launcher.cmake define for one target or another.
         *(f'-D{name}=""' for name in ("QILIN_VERSION", "QILIN_LAUNCHER_VERSION", "QILIN_RUNTIME_SOURCE", "QILIN_LAUNCHER_SOURCE", "QILIN_EXE")),
         "-DVK_NO_PROTOTYPES", "-DVOLK_NAMESPACE", "-DIMGUI_IMPL_VULKAN_USE_VOLK", "-DIMGUI_DISABLE_OBSOLETE_FUNCTIONS"]
OURS = ["recomp/runtime", "recomp/src", "recomp/runtime/host", "recomp/runtime/gfx", "recomp/runtime/platform",
        "recomp/runtime/ui", "recomp/runtime/audio", "tools/player-kit/launcher"]
THEIRS = ["third_party/volk", "third_party/vulkan-headers/include", "third_party/zydis/include",
          "third_party/zydis/dependencies/zycore/include", "third_party/imgui", "third_party/imgui/backends"]
# What is changed: the tests (ctest names) that would notice. Every line that
# matches adds its own.
TESTS = [
    (r"recomp/src/|recomp/tests/|tools/difftest/harness", ["qilin_tests", "qilin_lifted_tests"]),
    (r"recomp/runtime/(guest\.hpp|dispatch\.cpp)", ["qilin_lifted_tests", "qilin_tests"]),
    (r"recomp/src/(game\.hpp|main\.cpp)|recomp/runtime/host/(aspect|comfort|play_as|game_fixes|time_\w+|story_skip|scene_tour|self_play|play_tools)\.", ["qilin_hooks_check"]),
    (r"recomp/runtime/host/comfort", ["qilin_comfort_tests"]),
    (r"recomp/runtime/(host/(play_tools|play_as|photo_camera|room_cells|room_path|self_play|fight_nearest|way|books|room_rules|goals|run_clock|screen_place)|ui/(room_rules|scene_clock|run_clock|medal_reach|bonus_books|goals))", ["qilin_play_tests"]),
    (r"recomp/runtime/host/time_(world|actors|ui|more)", ["qilin_time_world_tests", "qilin_time_actors_tests", "qilin_time_ui_tests", "qilin_time_more_tests"]),
    (r"recomp/runtime/(host/(mods|kernel_io|inflate)|ui/mods_shown)", ["qilin_mods_tests"]),
    (r"recomp/runtime/host/(other_ghouls|kernel_io|inflate)", ["qilin_other_ghouls_tests"]),
    (r"tools/(mod_files|tests/mod_files_test)\.py", ["qilin_mod_files_test"]),
    (r"recomp/runtime/host/trouble", ["qilin_trouble_tests"]),
    (r"recomp/runtime/host/(precise_wait|clock|tsc)", ["qilin_precise_wait_test", "qilin_tsc_test"]),
    (r"recomp/runtime/host/fine_condition", ["qilin_fine_condition_test"]),
    (r"recomp/runtime/host/d3d", ["qilin_d3d_lifetime_tests", "qilin_d3d_vertex_cache_tests"]),
    (r"recomp/runtime/host/", ["qilin_host_tests"]),
    (r"recomp/runtime/gfx/", ["qilin_gfx_format_tests", "qilin_gfx_tests"]),
    (r"recomp/runtime/audio/", ["qilin_audio_tests"]),
    (r"recomp/runtime/platform/", ["qilin_platform_tests", "qilin_settings_tests", "qilin_saves_tests"]),
    (r"recomp/runtime/ui/", ["qilin_settings_tests", "qilin_menu_words_test"]),
    (r"tools/player-kit/launcher/", ["qilin_launcher_test", "qilin_launcher_build_test", "qilin_launcher_cleanup_test"]),
    (r"tools/player-kit/android/", ["qilin_android_check"]),
    (r".*\.sh$", ["qilin_shell_syntax_test"]),
    (r".*\.(ps1|bat)$", ["qilin_powershell_syntax_test"]),
]
SCRIPTS = {"qilin_hooks_check", "qilin_android_check", "qilin_shell_syntax_test", "qilin_powershell_syntax_test", "qilin_mod_files_test"}  # nothing to build


def git(*args):
    return subprocess.run(["git", "-C", str(ROOT), "-c", "core.quotepath=off", *args], check=True, capture_output=True, text=True,
                          encoding="utf-8").stdout.splitlines()


def includers(headers):
    """The .cpp files that name one of these headers (or .inc files) in an #include."""
    names = {pathlib.PurePosixPath(h).name for h in headers}
    found = []
    for path in git("ls-files", "recomp/*.cpp", "tools/*.cpp"):
        file = ROOT / path
        if file.is_file() and names & {pathlib.PurePosixPath(i).name for i in re.findall(r'^\s*#\s*include\s*"([^"]+)"', file.read_text(encoding="utf-8"), re.M)}:
            found.append(path)
    return found


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", default="build", help="a configured build folder (default: build)")
    ap.add_argument("--since", default="HEAD", help="changed since this commit or branch (default: HEAD)")
    ap.add_argument("--target", help="compile for this system, with zig: x86_64-linux-gnu, aarch64-linux-gnu, x86_64-windows-gnu")
    ap.add_argument("--list", action="store_true", help="only say what would be compiled and tested")
    ap.add_argument("--run", action="store_true", help="build the tests concerned in --build and run them")
    args = ap.parse_args()

    changed = sorted(set(git("diff", "--name-only", "--diff-filter=d", args.since)) | set(git("ls-files", "--others", "--exclude-standard")))
    if not changed:
        print(f"nothing has changed since {args.since}")
        return 0
    ours = [p for p in changed if re.match(r"(recomp|tools)/", p)]
    sources = {p for p in ours if p.endswith(".cpp")}
    if headers := [p for p in ours if p.endswith((".hpp", ".inc"))]:
        sources |= set(includers(headers))
    tests = []
    for pattern, names in TESTS:
        if any(re.match(pattern, p) for p in changed):
            tests += [n for n in names if n not in tests]
    sources = sorted(s for s in sources if not pathlib.PurePosixPath(s).name.startswith("ios"))  # Xcode's alone
    print(f"{len(changed)} files changed, {len(sources)} to compile")

    build = (ROOT / args.build).resolve()
    failed = []
    if args.list:
        print("".join(f"  {s}\n" for s in sources), end="")
    elif sources:
        zig = [sys.executable, "-m", "ziglang", "c++"]
        cxx = shlex.split(os.environ.get("CXX", ""), posix=os.name != "nt") or ([shutil.which("c++")] if shutil.which("c++") else zig)
        if args.target:
            cxx = [*zig, "-target", args.target]
        include = [f"-I{ROOT / p}" for p in OURS]
        for p in [*(ROOT / t for t in THEIRS), build / "_deps/sdl3-src/include"]:
            include += ["-isystem", str(p)]
        with tempfile.TemporaryDirectory() as out:
            for source in sources:
                done = subprocess.run([*cxx, *FLAGS, *include, str(ROOT / source), "-o", os.path.join(out, "changed.o")],
                                      capture_output=True, text=True, encoding="utf-8", errors="replace")
                print(f"  {'ok    ' if done.returncode == 0 else 'FAILED'} {source}", flush=True)
                if done.returncode != 0:
                    failed.append(source)
                    print(done.stderr)
                    if "SDL3/" in done.stderr and "file not found" in done.stderr:
                        print(f"(SDL's headers: configure a build in {build} first, or name yours with --build)")
    if tests:
        print("tests that answer for these changes:\n  ctest --test-dir " + args.build + " -C Release --output-on-failure -R \"^(" + "|".join(tests) + ")$\"")
    if failed:
        print(f"{len(failed)} of {len(sources)} files don't compile")
        return 1
    if args.run and tests:
        if targets := [t for t in tests if t not in SCRIPTS]:
            subprocess.run(["cmake", "--build", str(build), "--config", "Release", "--parallel", str(os.cpu_count() or 1), "--target", *targets], check=True)
        return subprocess.run(["ctest", "--test-dir", str(build), "-C", "Release", "--output-on-failure", "--no-tests=error",
                               "-R", "^(" + "|".join(tests) + ")$"]).returncode
    return 0


if __name__ == "__main__":
    sys.exit(main())
