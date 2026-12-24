#!/usr/bin/env python3
"""Puts the functions' names into a profile of a build without a PDB.

    python3 tools/check/profile_names.py BUILD profile.txt > named.txt

QILIN_PROFILE takes its names from the PDB; a plain build has none, and its
profile (and the .folded files beside it) says qilin_run+0x6020df. BUILD is the
folder with that very qilin_run.exe, its build.ninja and its object files (MSVC,
x64). The function an address is in comes from the program's .pdata; its first
bytes are then looked for in the object files, less what the linker fills in.
Of functions with the same bytes one's name is given; one that isn't in the
build's own objects is called sub_ADDRESS. No program is run and nothing
written. Needs nothing but Python.
"""
import argparse
import bisect
import collections
import os
import re
import struct
import sys

MOST = 160   # bytes of a function compared
LEAST = 16   # shorter ones aren't told apart


class Program:
    def __init__(self, path):
        with open(path, "rb") as f:
            self.data = data = f.read()
        pe = struct.unpack_from("<I", data, 0x3C)[0]
        count, first = struct.unpack_from("<H", data, pe + 6)[0], pe + 24 + struct.unpack_from("<H", data, pe + 20)[0]
        self.sections = []
        pdata = None
        for at in range(first, first + 40 * count, 40):
            _, va, size, raw = struct.unpack_from("<IIII", data, at + 8)
            self.sections.append((va, size, raw))
            if data[at:at + 8].rstrip(b"\0") == b".pdata":
                pdata = raw, size
        if not pdata:
            sys.exit(f"{path} has no .pdata: not an x64 program?")
        self.ranges = []  # begin, end, the function it is a part of
        for at in range(pdata[0], pdata[0] + pdata[1] // 12 * 12, 12):
            begin, end, unwind = struct.unpack_from("<III", data, at)
            if not begin:
                continue
            info = self.offset(unwind)
            whole = begin
            if data[info] >> 3 & 4:  # chained: a part of another
                whole = struct.unpack_from("<I", data, info + 4 + (data[info + 2] + 1 & ~1) * 2)[0]
            self.ranges.append((begin, end, whole))
        self.ranges.sort()
        self.begins = [r[0] for r in self.ranges]

    def offset(self, rva):
        for va, size, raw in self.sections:
            if va <= rva < va + size:
                return raw + rva - va
        sys.exit(f"address {rva:#x} is outside the program")

    def function(self, rva):
        for _ in range(8):
            i = bisect.bisect_right(self.begins, rva) - 1
            if i < 0 or rva >= self.ranges[i][1]:
                return None
            begin, _, whole = self.ranges[i]
            if whole == begin:
                return begin
            rva = whole
        return None


def functions(data):
    """Each function of an object file: name, bytes, and which of them the linker leaves alone."""
    if struct.unpack_from("<HH", data, 0) == (0, 0xFFFF):  # /bigobj
        count, symbols, n = struct.unpack_from("<III", data, 44)
        first, size, big = 56, 20, True
    else:
        count, (symbols, n) = struct.unpack_from("<H", data, 2)[0], struct.unpack_from("<II", data, 8)
        first, size, big = 20 + struct.unpack_from("<H", data, 16)[0], 18, False
    strings = symbols + n * size
    found = collections.defaultdict(list)
    i = 0
    while i < n:
        at = symbols + i * size
        value, section, kind = struct.unpack_from("<IiH" if big else "<IhH", data, at + 8)
        if kind == 0x20 and section > 0:
            if data[at:at + 4] == b"\0" * 4:
                name = strings + struct.unpack_from("<I", data, at + 4)[0]
                name = data[name:data.index(b"\0", name)]
            else:
                name = data[at:at + 8].rstrip(b"\0")
            found[section].append((value, name.decode("latin1")))
        i += 1 + data[at + size - 1]
    for section, names in found.items():
        at = first + 40 * (section - 1)
        size_raw, raw, relocations, _, many = struct.unpack_from("<IIIIH", data, at + 16)
        if struct.unpack_from("<I", data, at + 36)[0] & 0x01000000 and many == 0xFFFF:
            many = struct.unpack_from("<I", data, relocations)[0]
        filled = set()
        for r in range(many):
            place, _, kind = struct.unpack_from("<IIH", data, relocations + 10 * r)
            filled.update(range(place, place + (8 if kind == 1 else 4)))
        names.sort()
        for k, (value, name) in enumerate(names):
            end = min(names[k + 1][0] if k + 1 < len(names) else size_raw, value + MOST)
            if end - value >= LEAST:
                yield (name, bytes(0 if j in filled else data[raw + j] for j in range(value, end)),
                       bytes(0 if j in filled else 255 for j in range(value, end)))


def objects(build):
    """The object files qilin_run.exe was linked from, by build.ninja."""
    made = {}
    with open(os.path.join(build, "build.ninja"), encoding="utf-8", errors="replace") as f:
        for line in f:
            m = re.match(r"build (qilin_\w+\.(?:exe|lib)): (.*)", line)
            if m:
                made[m[1]] = m[2]
    if "qilin_run.exe" not in made:
        sys.exit(f"{build}/build.ninja makes no qilin_run.exe")
    libraries = [m for m in re.findall(r"qilin_\w+\.lib", made["qilin_run.exe"]) if m in made]
    for target in dict.fromkeys(["qilin_run.exe"] + libraries):
        for path in re.findall(r"(?:[^ $]|\$.)+\.obj\b", made[target]):
            yield os.path.join(build, re.sub(r"\$(.)", r"\1", path).replace("\\", "/"))


class Names:
    def __init__(self, build):
        self.program = Program(os.path.join(build, "qilin_run.exe"))
        self.known = collections.defaultdict(list)  # by the first four bytes, or b"" where the linker fills one
        self.memo = {}
        for path in objects(build):
            if os.path.exists(path):
                with open(path, "rb") as f:
                    for name, code, mask in functions(f.read()):
                        self.known[code[:4] if mask[:4] == b"\xff" * 4 else b""].append((name, code, mask))

    def name(self, rva):
        begin = self.program.function(rva)
        if begin is None:
            return None
        if begin not in self.memo:
            at = self.program.offset(begin)
            code = self.program.data[at:at + MOST]
            best = ""
            most = 0
            for key in (code[:4], b""):
                for name, want, mask in self.known.get(key, ()):
                    if most < len(want) <= len(code) and all(a & m == b for a, m, b in zip(code, mask, want)):
                        best, most = name, len(want)
            self.memo[begin] = re.sub(r"^\?+([^@?]+)@.*", r"\1", best) or f"sub_{begin:x}"
        return self.memo[begin]


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("build")
    p.add_argument("profile", nargs="+")
    a = p.parse_args()
    names = Names(a.build)
    for path in a.profile:
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                sys.stdout.write(re.sub(r"qilin_run\+0x([0-9a-f]+)", lambda m: names.name(int(m[1], 16)) or m[0], line))


if __name__ == "__main__":
    main()
