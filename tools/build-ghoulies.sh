#!/bin/sh
# Builds the game in one go from the source on Linux (a Raspberry Pi too) and
# macOS, as tools/build-ghoulies.ps1 does on Windows: the recompiler, the lift
# of your disc's default.xbe, then the game. Run it again after an update:
# only what changed is rebuilt.
#
#   sh tools/build-ghoulies.sh [<disc image, extracted disc folder or default.xbe>] [--pull] [--play] [--jobs N]
#
# The disc is needed the first time only: an image is extracted to
# build-game/disc, a folder is used where it is, and build-game/disc-folder.txt
# remembers it. --pull gets the latest code first, --play starts the game
# after. --jobs: how many files to compile at once (by default as many as the
# processor's cores and the memory allow: each takes up to about a gigabyte).
# CC and CXX name another compiler. README.md, Building, lists what it needs.
set -eu
unset CDPATH
root=$(cd "$(dirname "$0")/.." && pwd)
build=$root/build-game
remembered=$build/disc-folder.txt
# default.xbe in the folder $1, in any letter case; else in the only folder
# inside it that has one (a disc's folder unpacked into another). Else nothing.
find_xbe() {
    for f in "$1"/[Dd][Ee][Ff][Aa][Uu][Ll][Tt].[Xx][Bb][Ee]; do
        if [ -f "$f" ]; then printf '%s\n' "$f"; return; fi
    done
    found=''
    for f in "$1"/*/[Dd][Ee][Ff][Aa][Uu][Ll][Tt].[Xx][Bb][Ee]; do
        [ -f "$f" ] || continue
        [ -z "$found" ] || return 0
        found=$f
    done
    [ -z "$found" ] || printf '%s\n' "$found"
}
say() { printf '%s\n' "$*"; }
fail() { printf 'Stopped: %s\n' "$*" >&2; exit 1; }

disc='' pull='' play='' jobs=''
while [ $# -gt 0 ]; do
    case $1 in
        --pull) pull=1 ;;
        --play) play=1 ;;
        --jobs)
            [ $# -gt 1 ] || fail "--jobs needs a number"
            shift
            jobs=$1
            case $jobs in ''|0|*[!0-9]*) fail "--jobs needs a number, not '$jobs'" ;; esac ;;
        -h|--help) sed -n '2,/^set -eu/p' "$0" | sed -e '$d' -e 's/^# \{0,1\}//'; exit 0 ;;
        -*) fail "unknown option $1 (--help lists them)" ;;
        *) [ -z "$disc" ] || fail "one disc only: '$disc' or '$1'"; disc=$1 ;;
    esac
    shift
done

command -v cmake > /dev/null 2>&1 || fail "CMake isn't installed (3.25 or later). Debian, Ubuntu, Raspberry Pi OS: sudo apt install cmake. macOS: brew install cmake."
if [ "$(uname)" = Darwin ] && ! xcode-select -p > /dev/null 2>&1; then
    fail "Apple's command line tools (the compiler) aren't installed: run xcode-select --install, then this again."
fi

if [ -n "$pull" ]; then
    say "== Getting the latest code"
    command -v git > /dev/null 2>&1 || fail "Git isn't installed, so the code can't be updated."
    before=$(git -C "$root" rev-parse HEAD) || fail "this folder isn't a git clone, so it can't update itself."
    git -C "$root" pull --ff-only || fail "git pull failed: the message above says why. 'git status' lists files changed here."
    if [ "$before" != "$(git -C "$root" rev-parse HEAD)" ]; then
        # The new copy of this script builds the new code.
        set --
        [ -z "$disc" ] || set -- "$disc"
        [ -z "$play" ] || set -- "$@" --play
        [ -z "$jobs" ] || set -- "$@" --jobs "$jobs"
        exec sh "$root/tools/build-ghoulies.sh" "$@"
    fi
fi

# The disc: the one given, else the one used last.
if [ -z "$disc" ] && [ -f "$remembered" ]; then disc=$(cat "$remembered"); fi
[ -n "$disc" ] || fail "say where your disc is: sh tools/build-ghoulies.sh <disc image (.iso, .xiso) or extracted folder>"
image=''
if [ -d "$disc" ]; then
    disc=$(cd "$disc" && pwd)
    xbe=$(find_xbe "$disc")
    [ -n "$xbe" ] || fail "$disc has no default.xbe: give the extracted disc's folder, which holds it."
    disc=$(dirname "$xbe")
elif [ -f "$disc" ]; then
    disc=$(cd "$(dirname "$disc")" && pwd)/$(basename "$disc")
    case $disc in
        */[Dd][Ee][Ff][Aa][Uu][Ll][Tt].[Xx][Bb][Ee]) disc=$(dirname "$disc") ;;
        *) image=$disc ;;
    esac
else
    fail "$disc isn't there (moved or deleted): give the disc's new place."
fi

# CMake refuses a build folder that was made somewhere else (the project's
# folder moved, renamed or copied): its own files go, what was recompiled and
# the disc stay. (Before the compiler is looked for, which a new build folder needs.)
if [ -f "$build/CMakeCache.txt" ]; then
    was=$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$build/CMakeCache.txt")
    made=$(sed -n 's/^CMAKE_CACHEFILE_DIR:INTERNAL=//p' "$build/CMakeCache.txt")
    if ! [ "$was/CMakeLists.txt" -ef "$root/CMakeLists.txt" ] || ! [ "$made/CMakeCache.txt" -ef "$build/CMakeCache.txt" ]; then
        say "Setting the build up again: the project folder was moved (it was built at $was)."
        rm -rf "$build/CMakeCache.txt" "$build/CMakeFiles" "$build"/_deps/*-subbuild
    fi
fi

# Compiler: the one named, or a system's versioned one where its default is too old for C++23's library.
if [ -z "${CXX:-}" ] && [ "$(uname)" = Linux ] && [ ! -f "$build/CMakeCache.txt" ]; then
    major=$(g++ -dumpversion 2> /dev/null | sed 's/\..*//')
    if [ "${major:-0}" -lt 14 ]; then
        command -v g++-14 > /dev/null 2>&1 || fail "GCC 14 or later isn't installed. Debian 13, Raspberry Pi OS (Trixie), Ubuntu 24.04: sudo apt install g++-14."
        CC=gcc-14 CXX=g++-14
        export CC CXX
    fi
fi

if [ -z "$jobs" ]; then
    if [ "$(uname)" = Darwin ]; then
        cores=$(sysctl -n hw.ncpu)
        megabytes=$(($(sysctl -n hw.memsize) / 1048576))
    else
        cores=$(nproc)
        # What is free now, not what the machine has: a Pi's desktop and browser take their share.
        megabytes=$(($(sed -n 's/^MemAvailable: *\([0-9]*\) kB/\1/p' /proc/meminfo) / 1024))
    fi
    jobs=$((megabytes / 1000))
    [ "$jobs" -le "$cores" ] || jobs=$cores
    [ "$jobs" -ge 1 ] || jobs=1
fi

mkdir -p "$build/gen"
say "== Configuring"
cmake -S "$root" -B "$build" -DCMAKE_BUILD_TYPE=Release -DQILIN_GEN_DIR="$build/gen" ||
    fail "configuring failed: the message above says why. On Linux, README.md (Building) lists the packages SDL needs; the first time also downloads SDL."
say "== Building the recompiler"
cmake --build "$build" --target qilin --parallel "$jobs" || fail "the recompiler didn't build."

say "== Checking the disc"
code=0
answer=$("$build/qilin" identify "${image:-$disc}" --json --allow-disc-image) || code=$?
message=$(printf '%s\n' "$answer" | sed -n 's/.*"message": *"\([^"]*\)".*/\1/p')
[ "$code" -eq 0 ] || fail "${message:-$answer}"
say "$message"
if [ -n "$image" ]; then
    say "== Extracting the disc image (once; about 3 GB)"
    # (By their real paths: one of the two may go through a link.)
    case $(cd "$(dirname "$image")" && pwd -P)/ in
        "$(cd "$build" && pwd -P)/disc/"* | "$(cd "$build" && pwd -P)/disc.partial/"*) fail "$image is in a folder this replaces with the extracted disc, which would delete it: move it somewhere else first." ;;
    esac
    # Beside its place first: one stopped half way isn't taken for the disc.
    rm -rf "$build/disc.partial"
    "$build/qilin" extract "$image" --out "$build/disc.partial" || fail "the disc image couldn't be extracted."
    rm -rf "$build/disc"
    mv "$build/disc.partial" "$build/disc"
    disc=$build/disc
fi
printf '%s\n' "$disc" > "$remembered"

xbe=$(find_xbe "$disc")
say "== Recompiling default.xbe into C++"
"$build/qilin" lift "$xbe" --out "$build/gen" || fail "default.xbe couldn't be recompiled."
if [ -s "$build/gen/failures.txt" ]; then fail "not all of default.xbe could be recompiled (see $build/gen/failures.txt)"; fi
cmake -S "$root" -B "$build" > /dev/null || fail "configuring with the recompiled code failed."
say "== Building Grabbed by the Ghoulies ($jobs files at once; the first time compiles the whole game)"
cmake --build "$build" --target qilin_run --parallel "$jobs" ||
    fail "the game didn't build. If a compiler was 'Killed', memory ran out: close other programs and run this again with --jobs 1; it goes on from the files already compiled."

say "Built: $build/qilin_run"
if [ -n "$play" ]; then exec "$build/qilin_run" --game-dir "$disc" "$xbe"; fi
say "Play:  sh tools/build-ghoulies.sh --play"
