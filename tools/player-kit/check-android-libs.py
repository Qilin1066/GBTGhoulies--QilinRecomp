#!/usr/bin/env python3
"""Check that a library linked for the Android app is one it can load.

A shared library for the ABI, laid out for 16 KB pages, needing only the system
libraries every Android 13 has, with SDL's entry points, and nothing left to
fix in its code: the runtime with a stand-in for the game's code
(CMakeLists.txt's ghoulies_kit_link_check), or one the app linked itself.

  check-android-libs.py --ndk <NDK> [--abi <ABI>] [--soname] <library>...
"""
import argparse
from pathlib import Path
import re
import subprocess
import sys

NEEDED = {"libandroid.so", "liblog.so", "libOpenSLES.so", "libdl.so", "libm.so", "libc.so"}
MACHINES = {"arm64-v8a": "AArch64", "x86_64": "Advanced Micro Devices X86-64"}


def check(readelf, library, machine, soname):
    text = subprocess.run([readelf, "--wide", "--file-header", "--program-headers", "--dynamic", "--dyn-syms", library],
                          check=True, capture_output=True, text=True).stdout
    problems = []

    def want(true, problem):
        if not true:
            problems.append(problem)

    want(re.search(r"Type:\s+DYN", text), "not a shared library")
    want(machine in text, f"not for {machine}")
    loads = [line.split() for line in text.splitlines() if line.split()[:1] == ["LOAD"]]
    want(loads and all(int(load[-1], 16) >= 0x4000 for load in loads), "not laid out for 16 KB pages")
    extra = set(re.findall(r"\(NEEDED\).*\[(.+?)\]", text)) - NEEDED
    want(not extra, f"needs {', '.join(sorted(extra))}, which the app doesn't have")
    want("(TEXTREL)" not in text, "its code would have to be changed as it loads, which Android refuses")
    if soname:
        want(re.search(r"\(SONAME\).*\[libmain\.so\]", text), "not named libmain.so")
    # Num, value, size, type, bind, visibility, section, name.
    symbols = {words[7] for words in map(str.split, text.splitlines())
               if len(words) == 8 and re.fullmatch(r"\d+:", words[0]) and words[6] != "UND"}
    for name in ("SDL_main", "JNI_OnLoad"):
        want(name in symbols, f"has no {name}")
    return problems


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--ndk", type=Path, required=True)
    parser.add_argument("--abi", choices=sorted(MACHINES), default="arm64-v8a")
    parser.add_argument("--soname", action="store_true", help="linked by the app itself, as libmain.so")
    parser.add_argument("libraries", nargs="+")
    args = parser.parse_args()
    readelf = next((args.ndk / "toolchains/llvm/prebuilt").glob("*/bin/llvm-readelf*"), None)
    if not readelf:
        parser.error(f"no llvm-readelf in {args.ndk}")
    failed = False
    for library in args.libraries:
        problems = check(readelf, library, MACHINES[args.abi], args.soname)
        print(f"{Path(library).name}: {'; '.join(problems) or 'ok'}")
        failed |= bool(problems)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
