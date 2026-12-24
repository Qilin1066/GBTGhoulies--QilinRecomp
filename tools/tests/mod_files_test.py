#!/usr/bin/env python3
"""tools/mod_files.py on made-up files: taken apart and put together, changed, and damaged."""
import contextlib, io, json, struct, sys, tempfile, unittest, zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import mod_files

MARK = 0x48E58836


def bundle():
    """Two resources written out by hand: a script of 5 bytes, and a texture with two pieces."""
    entries = b"aid_script_one".ljust(128, b"\0") + struct.pack("<8I", 2, 7, MARK, 2, 0, 5, 0, 0)
    entries += b"aid_texture_two".ljust(128, b"\0") + struct.pack("<8I", 1, 8, MARK, 2, 5, 3, 0, 24 + 48 + 104)
    table = struct.pack("<6I", 24, 2, 0, 32, 32, 16)
    large, own = b"p" * 32 + b"q" * 16, b"HELLO" + b"tex"
    head, at = struct.pack("<2HI", 2, 1, 0), 40
    for one in (entries, table, large, own):
        head += struct.pack("<2I", at, len(one))
        at += len(one)
    return head, entries + table + large + own


def texts(all_of_them, after=b"TAIL"):
    places = letters = b""
    for key, text in [*all_of_them, (0xFFFF, "")]:
        places += struct.pack("<HI", key, len(letters) // 2)
        letters += (text + "\0").encode("utf-16-le")
    end = 0x24 + len(places) + len(letters)
    body = b"some_name\0" + b"LSBL" + struct.pack("<8I", 28, 4, 28, end, end + 2, 0, end - 28, len(all_of_them)) + places + letters + after
    return struct.pack("<8I", 16, 1, MARK, 2, 32, len(body), 0, 0) + body


class ModFiles(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.at = Path(folder.name)

    def run_it(self, *arguments):
        with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()) as said:
            code = mod_files.main([str(a) for a in arguments])
        return code, said.getvalue()

    def there(self, name, data):
        (self.at / name).write_bytes(data)
        return self.at / name

    def test_bundle(self):
        head, plain = bundle()
        source, work, made = self.there("a.bnl", head + zlib.compress(plain)), self.at / "work", self.at / "mod/bundles/a.bnl"
        self.assertEqual(self.run_it("unpack", source, work)[0], 0)
        self.assertEqual((work / "0001 texture_two.1").read_bytes(), b"q" * 16)
        self.assertEqual(self.run_it("pack", work, made)[0], 0)
        data = made.read_bytes()
        self.assertEqual((data[:40], zlib.decompress(data[40:])), (head, plain))
        # A longer script and a larger piece: what follows them moves on.
        (work / "0000 script_one.own").write_bytes(b"HELLO, YOU")
        (work / "0001 texture_two.0").write_bytes(b"P" * 64)
        self.assertEqual(self.run_it("pack", work, made)[0], 0)
        one, two = mod_files.bundle_parts(made.read_bytes())
        self.assertEqual(one, ("aid_script_one", 2, 7, b"HELLO, YOU", [], 0))
        self.assertEqual(two, ("aid_texture_two", 1, 8, b"tex", [b"P" * 64, b"q" * 16], 104))
        # A piece the game's memory can't take, and a list that points elsewhere: said, and the mod's file stays.
        data = made.read_bytes()
        (work / "0001 texture_two.0").write_bytes(b"P" * 63)
        code, said = self.run_it("pack", work, made)
        self.assertEqual((code, "multiple of 16" in said, made.read_bytes()), (1, True, data))
        (work / "list.json").write_text((work / "list.json").read_text().replace("0001 texture_two", "../0001 texture_two"))
        self.assertIn("elsewhere", self.run_it("pack", work, made)[1])

    def test_damaged_bundles(self):
        head, plain = bundle()
        packed = zlib.compress(plain)
        wrong_table = bytearray(plain)
        wrong_table[320 + 12:320 + 16] = struct.pack("<I", 1 << 20)  # a piece longer than all
        for data in (b"", head, head + packed[:-9], head + packed[:-4] + b"\0\0\0\0", head[:12] + b"\1" + head[13:] + packed, head + zlib.compress(plain + b"x"),
                     head + zlib.compress(bytes(wrong_table)), b"\0" * 400):
            self.assertEqual(self.run_it("unpack", self.there("bad", data), self.at / "work")[0], 1)
            self.assertFalse((self.at / "work").exists())

    def test_texts(self):
        said = [(1, "One"), (5, 'Zwei "und"\nmehr \u00e9\u20ac'), (9, "")]
        source, work, made = self.there("1a2b3c4d", texts(said)), self.at / "t.json", self.at / "mod/1a2b3c4d"
        self.assertEqual(self.run_it("unpack", source, work)[0], 0)
        self.assertEqual(self.run_it("pack", work, made)[0], 0)
        self.assertEqual(made.read_bytes(), source.read_bytes())
        # Changed in the file as an editor would: the same file as one made with those texts.
        kept = json.loads(work.read_text(encoding="utf-8"))
        kept["texts"][0][1] = "Another, longer one"
        work.write_text(json.dumps(kept), encoding="utf-8-sig")  # (Windows' older Notepad saves so)
        self.assertEqual(self.run_it("pack", work, made)[0], 0)
        self.assertEqual(made.read_bytes(), texts([(1, "Another, longer one"), *said[1:]]))
        for data in (source.read_bytes()[:90], source.read_bytes().replace(b"LSBL", b"LSBX")):
            self.assertEqual(self.run_it("unpack", self.there("bad", data), self.at / "no.json")[0], 1)

    def test_nothing_overwritten(self):
        disc = self.at / "disc"
        (disc / "loctext").mkdir(parents=True)
        (disc / "default.xbe").write_bytes(b"")
        source = self.there("disc/loctext/1a", texts([(1, "One")]))
        work = self.at / "t.json"
        self.assertEqual(self.run_it("unpack", source, work)[0], 0)
        self.assertEqual(self.run_it("unpack", source, work)[0], 1)  # (what was edited there stays)
        for to in (source, disc / "new/file"):
            self.assertIn("the game's disc", self.run_it("pack", work, to)[1])
        self.assertEqual(source.read_bytes(), texts([(1, "One")]))
        self.assertFalse((disc / "new").exists())


if __name__ == "__main__":
    unittest.main()
