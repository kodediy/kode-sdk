#!/usr/bin/env python3
"""Tests for tools/mkkfw.py, the packer that wraps an image in a .kfw container.

    python3 -m unittest discover -s arduino/tools/tests

Every assertion unpacks the header with offsets spelled out here, so a change
to the packer's layout has to be a deliberate change to both sides. The last
test compares the output with the kodeOS tree's own copy of the packer when
KODEOS_TOOLS names that tools folder, and is skipped otherwise.
"""
import hashlib
import json
import os
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib
from pathlib import Path

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parent.parent.parent.parent / "tools"
sys.path.insert(0, str(TOOLS))

import mkkfw  # noqa: E402

HEADER_LEN = 72
HEADER_CRC_SPAN = 52
HEADER_CRC_AT = 52
TARGET_APP = 1
BLOCK_MAGIC_AT = 72
APP_JSON = {"kode": "1", "name": "Scope", "description": "Two-channel scope"}


def esp_crc(data):
    return zlib.crc32(data, 0xFFFFFFFF) & 0xFFFFFFFF


class MkkfwTest(unittest.TestCase):
    def setUp(self):
        self.image = bytes([0xE9]) + bytes(4095)

    def test_header_is_72_bytes_with_magic_and_version(self):
        pkg = mkkfw.build(self.image, 0, "", False)
        self.assertEqual(struct.unpack_from("<4sHH", pkg), (b"KFW1", 1, HEADER_LEN))
        self.assertEqual(len(pkg), HEADER_LEN + len(self.image))

    def test_header_crc_covers_the_first_52_bytes(self):
        pkg = mkkfw.build(self.image, 0, "", True)
        (stored,) = struct.unpack_from("<I", pkg, HEADER_CRC_AT)
        self.assertEqual(stored, esp_crc(pkg[:HEADER_CRC_SPAN]))

    def test_sha256_is_of_the_image(self):
        pkg = mkkfw.build(self.image, 0, "", True)
        self.assertEqual(pkg[20:52], hashlib.sha256(self.image).digest())

    def test_name_of_16_bytes_is_refused(self):
        out = Path(tempfile.mkdtemp()) / "x.kfw"
        src = out.with_name("in.bin")
        src.write_bytes(self.image)
        run = subprocess.run(
            [sys.executable, str(TOOLS / "mkkfw.py"), "--target", "app",
             "--name", "a" * 16, str(src), str(out)],
            capture_output=True, text=True)
        self.assertEqual(run.returncode, 1)
        self.assertFalse(out.exists())

    def test_appdata_sets_flag_1_and_puts_KAD1_after_the_header(self):
        body = json.dumps(APP_JSON, separators=(",", ":")).encode("ascii")
        pkg = mkkfw.build(self.image, TARGET_APP, "scope", False, (body, b""))
        (flags,) = struct.unpack_from("<H", pkg, 10)
        self.assertEqual(flags, 1)
        self.assertEqual(pkg[BLOCK_MAGIC_AT:BLOCK_MAGIC_AT + 4], b"KAD1")

    def test_output_is_byte_identical_to_the_kodeos_packer(self):
        tools = os.environ.get("KODEOS_TOOLS")
        if not tools or not (Path(tools) / "mkkfw.py").is_file():
            self.skipTest("KODEOS_TOOLS does not name the kodeOS tools folder")
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            (tmp / "in.bin").write_bytes(self.image)
            data = tmp / "ad"
            data.mkdir()
            (data / "app.json").write_text(json.dumps(APP_JSON))
            cases = [["--target", "os"], ["--target", "c5", "--no-compress"],
                     ["--target", "app", "--name", "scope"],
                     ["--target", "app", "--name", "scope", "--appdata", str(data)]]
            for n, args in enumerate(cases):
                ours, theirs = tmp / f"o{n}.kfw", tmp / f"t{n}.kfw"
                for packer, out in ((TOOLS, ours), (Path(tools), theirs)):
                    subprocess.run([sys.executable, str(packer / "mkkfw.py"), *args,
                                    str(tmp / "in.bin"), str(out)],
                                   check=True, capture_output=True)
                self.assertEqual(ours.read_bytes(), theirs.read_bytes(), args)


if __name__ == "__main__":
    unittest.main()
