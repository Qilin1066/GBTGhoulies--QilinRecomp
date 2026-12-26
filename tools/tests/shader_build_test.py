#!/usr/bin/env python3
"""The shader build scripts' downloads (tools/shader_build_common.py): a refusal that may pass is tried
again, one that stays isn't, and what came is held to its checksum. Offline, no shader compiler.

  python3 tools/tests/shader_build_test.py
"""
import http.client
import io
import pathlib
import ssl
import struct
import sys
import tempfile
import unittest
import urllib.error
from unittest.mock import patch

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1]))

import shader_build_common as shaders


class ShaderBuildTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = pathlib.Path(folder.name)

    def test_download_second_address(self):
        first = "https://raw.githubusercontent.com/owner/name/c0/a/file.h"
        second = "https://cdn.jsdelivr.net/gh/owner/name@c0/a/file.h"
        self.assertEqual(shaders.second_address(first), second)
        for other in ("https://raw.githubusercontent.com/Qilin1066/name/c0/a.h", "https://example.invalid/a/b/c/d"):
            self.assertIsNone(shaders.second_address(other))

        def tried(second_answers):
            asked = []

            def urlopen(request, timeout):
                asked.append(request.full_url)
                if request.full_url == second and second_answers:
                    return io.BytesIO(b"whole")
                raise urllib.error.HTTPError(request.full_url, 503, "refused", None, None)

            with patch.object(shaders.urllib.request, "urlopen", urlopen), patch.object(shaders.time, "sleep"), \
                 patch.object(shaders.sys, "stderr", io.StringIO()):
                try:
                    return shaders.download(first), asked
                except OSError as error:
                    return error.code, asked

        # Refused twice: then the second address, and the first again where that has nothing either.
        self.assertEqual(tried(True), (b"whole", [first, first, second]))
        self.assertEqual(tried(False), (503, [first, first, second, first, second, first]))

    def test_cpp_reserved_names_are_refused(self):
        # Metal's language is C++: a shader with a variable named `register` is refused there.
        def module(name, member=False):
            text = name.encode() + b"\0"
            text += b"\0" * (-len(text) % 4)
            body = struct.unpack(f"<{len(text) // 4}I", text)
            operands = (1, 0, *body) if member else (1, *body)
            return (0x07230203, 0x00010600, 0, 2, 0, (len(operands) + 1) << 16 | (6 if member else 5), *operands)

        for name, member in (("register", False), ("register", True), ("template", False), ("this(u1;", False)):
            with self.subTest(name=name, member=member), self.assertRaisesRegex(ValueError, "reserved word in C"):
                shaders.checked_words(module(name, member), "shader")
        for name in ("reg", "registers", "main", ""):
            with self.subTest(name=name):
                shaders.checked_words(module(name), "shader")

    def test_download_tries_again(self):
        class Answer:
            def __init__(self, data):
                self.data = data

            def __enter__(self):
                return self

            def __exit__(self, *_):
                return False

            def read(self):
                if isinstance(self.data, Exception):
                    raise self.data
                return self.data

        def refused(code):
            return urllib.error.HTTPError("https://example.invalid/a", code, "refused", None, None)

        def tried(answers):
            with patch.object(shaders.urllib.request, "urlopen", side_effect=answers) as urlopen, \
                 patch.object(shaders.time, "sleep") as sleep, patch.object(shaders.sys, "stderr", io.StringIO()):
                try:
                    data = shaders.download("https://example.invalid/a")
                except OSError as error:
                    data = error
                return data, urlopen.call_count, [call.args[0] for call in sleep.call_args_list]

        # A busy server, a connection refused, one broken off in the middle: again, each time after a longer pause.
        broken = http.client.IncompleteRead(b"par")
        self.assertEqual(tried([refused(503), urllib.error.URLError(ConnectionResetError()), Answer(broken), Answer(b"whole")]),
                         (b"whole", 4, [3, 10, 30]))
        self.assertEqual(tried([refused(429), Answer(b"whole")]), (b"whole", 2, [3]))
        # Not without end, and not for an answer that stays the same.
        error, tries, _ = tried([refused(503)] * 9)
        self.assertEqual((error.code, tries), (503, 4))
        for lasting in (refused(404), refused(403), urllib.error.URLError(ssl.SSLCertVerificationError("not trusted"))):
            error, tries, _ = tried([lasting] * 9)
            self.assertIs(error, lasting)
            self.assertEqual(tries, 1)

        # What came is still held to its checksum, and a wrong file isn't fetched again.
        (self.root / "third_party.txt").write_text(f"{'a' * 64} file.h https://example.invalid/a\n", encoding="utf-8")
        with patch.object(shaders.urllib.request, "urlopen", return_value=io.BytesIO(b"other")) as request:
            with self.assertRaisesRegex(ValueError, "pinned SHA-256"):
                shaders.third_party(self.root, self.root, self.root / "scratch")
            request.assert_called_once()


if __name__ == "__main__":
    unittest.main()
