#!/usr/bin/env bash
# Full local check against your own copy of the game (not run in CI: the XBE
# can't be distributed).
#
#   tools/check/check_xbe.sh /path/to/default.xbe [build-dir]
#
# 1. unit tests
# 2. function discovery / CFG summary
# 3. Zydis vs LLVM cross-check on every reachable instruction (strict) and on a
#    linear sweep of every code section (known-benign classes reported;
#    skipped if there is no libLLVM)
# 4. differential test of the lifted C++ against the original x86 under
#    Unicorn (skipped if the unicorn or mpmath Python package is missing)
set -euo pipefail
unset CDPATH  # (set, a relative cd can go to a folder of that name elsewhere and prints it: $(cd ... && pwd) would hold it twice)
XBE=${1:?usage: check_xbe.sh /path/to/default.xbe [build-dir]}
BUILD=${2:-build}
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT

"$BUILD/qilin_tests"
"$BUILD/qilin" cfg "$XBE"
"$BUILD/qilin" insns "$XBE" -o "$OUT/reach.txt"
"$BUILD/qilin" insns "$XBE" --linear -o "$OUT/linear.txt"
decoder=0
python3 "$HERE/verify_decoder.py" --reachable "$OUT/reach.txt" --linear "$OUT/linear.txt" || decoder=$?
if [ "$decoder" -eq 3 ]; then
    echo "skipping the decoder cross-check: no libLLVM"
elif [ "$decoder" -ne 0 ]; then
    exit "$decoder"
fi
if python3 -c "import unicorn, mpmath" 2>/dev/null; then
    python3 "$HERE/../difftest/difftest.py" --qilin "$BUILD/qilin" --xbe "$XBE" --work "$OUT/difftest" \
        --cxx "${CXX:-c++}" --trials 8 --variants 2
else
    echo "skipping differential test: pip install unicorn mpmath"
fi
