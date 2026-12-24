#!/usr/bin/env python3
"""For makers of mods (docs/mods.md): one of the game's files taken apart, and put together again.

    python tools/mod_files.py unpack DISC/bundles/common.bnl  WORK/common
    python tools/mod_files.py pack   WORK/common              MODS/My mod/bundles/common.bnl
    python tools/mod_files.py unpack DISC/loctext/english/1a2b3c4d  WORK/menu.json
    python tools/mod_files.py pack   WORK/menu.json           "MODS/My mod/loctext/english/1a2b3c4d"

A bundle becomes a folder: list.json, the resources in their order, and for each its own bytes
(NAME.own) and its pieces (NAME.0, NAME.1, ...: a texture's picture, a model's shapes). A file of
texts becomes one .json with all of them. Put together unchanged, a file has the same contents.
The disc's folder is only read: nothing is written into it."""
import json, os, re, struct, sys, zlib
from pathlib import Path

HEAD, ENTRY, NAME, MARK, VERSION = 0x28, 0xA0, 0x80, 0x48E58836, 2
MOST = 48 << 20  # unpacked, as host/mods.cpp has it for the console's 64 MB
LIST = "list.json"


class Wrong(Exception):
    pass


def words(data, at, count):
    if at < 0 or at + 4 * count > len(data):
        raise Wrong("it is cut short, or isn't laid out as the game's files are")
    return struct.unpack_from(f"<{count}I", data, at)


def part(data, at, size, end):
    if at + size > end:
        raise Wrong("a part of it lies outside it")
    return data[at:at + size]


# ---- Bundles

def bundle_parts(data):
    """The resources of a bundle: name, kind, time, own bytes, pieces, and what its size says beyond them."""
    (first, zero, *places) = words(data, 0, 10)
    count = first & 0xFFFF
    starts, sizes = places[::2], places[1::2]
    if first >> 16 != 1 or zero or starts != [HEAD + sum(sizes[:k]) for k in range(4)] or sizes[0] != count * ENTRY:
        raise Wrong("it isn't a bundle")
    if sum(sizes) > MOST:
        raise Wrong("it is too large for the game")
    unpacker = zlib.decompressobj()
    try:
        plain = data[:HEAD] + unpacker.decompress(data[HEAD:], sum(sizes) + 1)
    except zlib.error as error:
        raise Wrong(f"it can't be unpacked: {error}") from None
    if len(plain) != HEAD + sum(sizes) or not unpacker.eof:
        raise Wrong("it doesn't unpack to the size it says")
    ends = [start + size for start, size in zip(starts, sizes)]
    found = []
    for k in range(count):
        at = HEAD + k * ENTRY
        name = plain[at:at + NAME].split(b"\0")[0].decode("latin-1")
        kind, time, mark, version, own, own_size, table, together = words(plain, at + NAME, 8)
        if mark != MARK or version != VERSION:
            raise Wrong(f"resource {k + 1} of its list isn't as the game's are")
        pieces, beyond = [], 0
        if together:
            length, many = words(plain, starts[1] + table, 2)
            if length != 8 + 8 * many:
                raise Wrong(f"the table of {name} isn't as the game's are")
            for p in range(many):
                piece, size = words(plain, starts[1] + table + 8 + 8 * p, 2)
                pieces.append(part(plain, starts[2] + piece, size, ends[2]))
            beyond = together - length - sum(map(len, pieces))
        found.append((name, kind, time, part(plain, starts[3] + own, own_size, ends[3]), pieces, beyond))
    return found


def bundle_from(resources):
    entries, tables, large, owns = bytearray(), bytearray(), bytearray(), bytearray()
    for name, kind, time, own, pieces, beyond in resources:
        letters = name.encode("latin-1")
        if not 0 < len(letters) < NAME or b"\0" in letters:
            raise Wrong(f"a name has to have 1 to {NAME - 1} letters: {name!r}")
        table = together = 0
        if pieces:
            table = len(tables)
            tables += struct.pack("<2I", 8 + 8 * len(pieces), len(pieces))
            for n, piece in enumerate(pieces):
                if len(piece) % 16:
                    raise Wrong(f"piece {n} of {name} has {len(piece)} bytes: it has to be a multiple of 16")
                tables += struct.pack("<2I", len(large), len(piece))
                large += piece
            together = 8 + 8 * len(pieces) + sum(map(len, pieces)) + beyond
        entries += letters.ljust(NAME, b"\0") + struct.pack("<8I", kind, time, MARK, VERSION, len(owns), len(own), table, together)
        owns += own
    count = len(entries) // ENTRY
    if count > 0xFFFF:
        raise Wrong("it has too many resources")
    head, at = struct.pack("<2HI", count, 1, 0), HEAD
    for piece in (entries, tables, large, owns):
        head += struct.pack("<2I", at, len(piece))
        at += len(piece)
    if at - HEAD > MOST:
        raise Wrong("it is too large for the game")
    return head + zlib.compress(bytes(entries + tables + large + owns), 9)


def unpack_bundle(data, to):
    resources = bundle_parts(data)
    if to.exists() and (not to.is_dir() or any(to.iterdir())):
        raise Wrong(f"{to} is there already: name a new folder")
    to.mkdir(parents=True, exist_ok=True)
    listed = []
    for k, (name, kind, time, own, pieces, beyond) in enumerate(resources):
        file = f"{k:04} " + re.sub(r"[^A-Za-z0-9_-]", "_", name.removeprefix("aid_"))
        (to / f"{file}.own").write_bytes(own)
        for n, piece in enumerate(pieces):
            (to / f"{file}.{n}").write_bytes(piece)
        listed.append({"name": name, "kind": kind, "time": time, "file": file, "pieces": len(pieces), "beyond": beyond})
    lines = ",\n".join(json.dumps(one, ensure_ascii=False) for one in listed)
    (to / LIST).write_text('{"bundle": 1, "resources": [\n' + lines + "\n]}\n", encoding="utf-8")
    return f"{len(resources)} resources"


def pack_bundle(folder):
    listed = json.loads((folder / LIST).read_text(encoding="utf-8-sig"))  # (an editor may put its mark before it)
    resources = []
    for one in listed["resources"]:
        file = one["file"]
        if re.search(r'[/\\:]', file):
            raise Wrong(f"{LIST} names a file elsewhere: {file}")
        read = lambda end: (folder / f"{file}.{end}").read_bytes()
        resources.append((one["name"], one["kind"], one["time"], read("own"), [read(n) for n in range(one["pieces"])], one["beyond"]))
    return bundle_from(resources), f"{len(resources)} resources"


# ---- Texts

def texts_of(data):
    """What lies before the list, the texts by their keys (the last one is the end's, with key 0xFFFF), and what lies after."""
    at = data.find(b"LSBL")
    if words(data, 0, 3)[2] != MARK or at < 0:
        raise Wrong("it isn't one of the game's files of texts")
    count, rows, end = words(data, at + 0x20, 1)[0] + 1, at + 0x24, at + words(data, at + 0x10, 1)[0]
    start = rows + count * 6
    if start > end or end > len(data) or (end - start) % 2:
        raise Wrong("its texts aren't laid out as the game's are")
    texts = data[start:end].decode("utf-16-le", "surrogatepass").split("\0")
    if len(texts) != count + 1 or texts[-1]:
        raise Wrong("its texts aren't laid out as the game's are")
    place, found = 0, []
    for k, text in enumerate(texts[:-1]):
        key, said = struct.unpack_from("<HI", data, rows + 6 * k)
        if said != place:
            raise Wrong("its texts aren't one after the other")
        found.append((key, text))
        place += len(text.encode("utf-16-le", "surrogatepass")) // 2 + 1
    return data[:rows], found, data[end:]


def file_of_texts(before, texts, after, old_end):
    places, letters = b"", b""
    for key, text in texts:
        if "\0" in text:
            raise Wrong(f"the text with key {key} has a 0 in it, which ends a text")
        places += struct.pack("<HI", key, len(letters) // 2)
        letters += text.encode("utf-16-le", "surrogatepass") + b"\0\0"
    new = bytearray(before + places + letters + after)
    at, longer = before.index(b"LSBL"), len(before) + len(places) + len(letters) - old_end
    struct.pack_into("<I", new, at + 0x20, len(texts) - 1)
    for where in (0x14, at + 0x10, at + 0x14, at + 0x18, at + 0x1C):  # the sizes and places after the texts
        if value := words(new, where, 1)[0]:
            struct.pack_into("<I", new, where, value + longer)
    return bytes(new)


def unpack_texts(data, to):
    before, texts, after = texts_of(data)
    if to.exists():
        raise Wrong(f"{to} is there already: name a new file")
    to.parent.mkdir(parents=True, exist_ok=True)
    lines = ",\n".join(json.dumps([key, text], ensure_ascii=False) for key, text in texts)
    whole = f'{{"texts": [\n{lines}\n],\n"end": {len(data) - len(after)}, "before": "{before.hex()}", "after": "{after.hex()}"}}\n'
    to.write_bytes(whole.encode("utf-8", "surrogatepass"))
    return f"{len(texts) - 1} texts"


def pack_texts(file):
    kept = json.loads(file.read_bytes().decode("utf-8", "surrogatepass").removeprefix("\ufeff"))
    texts = kept["texts"]
    return file_of_texts(bytes.fromhex(kept["before"]), texts, bytes.fromhex(kept["after"]), kept["end"]), f"{len(texts) - 1} texts"


# ----

def not_on_the_disc(to):
    for folder in Path(to).resolve().parents:
        if (folder / "default.xbe").exists():
            raise Wrong(f"{folder} is the game's disc, which stays as it is: write elsewhere")


def main(arguments):
    if len(arguments) != 3 or arguments[0] not in ("unpack", "pack"):
        print(__doc__, file=sys.stderr)
        return 2
    source, to = Path(arguments[1]), Path(arguments[2])
    try:
        not_on_the_disc(to)
        if arguments[0] == "unpack":
            data = source.read_bytes()
            said = (unpack_texts if words(data, 0, 3)[2] == MARK else unpack_bundle)(data, to)
        else:
            data, said = pack_bundle(source) if source.is_dir() else pack_texts(source)
            to.parent.mkdir(parents=True, exist_ok=True)
            half = to.with_name(to.name + ".part")  # (the game may be reading the one that is there)
            half.write_bytes(data)
            os.replace(half, to)
    except Wrong as wrong:
        print(f"{source}: {wrong}", file=sys.stderr)
        return 1
    except (KeyError, TypeError, ValueError, struct.error, RecursionError) as error:
        print(f"{source}: it isn't as this script writes them: {error!r}", file=sys.stderr)
        return 1
    except OSError as error:
        print(error, file=sys.stderr)
        return 1
    print(f"{to}: {said}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
