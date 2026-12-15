#!/usr/bin/env python3
"""Tests for components/kbsp/tools/mkkfw.py, the packer that wraps an image in a .kfw container.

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
from unittest import mock
from pathlib import Path

sys.dont_write_bytecode = True
TOOLS = Path(__file__).resolve().parent.parent.parent.parent / "components" / "kbsp" / "tools"
sys.path.insert(0, str(TOOLS))

import mkkfw  # noqa: E402

HEADER_LEN = 72
HEADER_CRC_SPAN = 52
HEADER_CRC_AT = 52
SHA_AT = 20
SHA_LEN = 32
FLAGS_AT = 10
NAME_AT = 56
NAME_LEN = 16
TARGET_APP = 1
FLAG_APPDATA = 0x0001
FLAG_FILES = 0x0002
BLOCK_MAGIC_AT = 72
REFUSED = 2
APP_JSON = {"kode": "1", "name": "Scope", "description": "Two-channel scope"}

FL_HDR_LEN = 16
FL_ENTRY_LEN = 48
FL_ENTRY_NAME_LEN = 40
FL_MAX_FILES = 64
FL_MAX_BYTES = 4194304
DEST_AUTO = 0
DEST_SD = 1
DEST_FLASH = 2

IMAGE_HDR_LEN = 24          # esp_image_header_t
SEGMENT_HDR_LEN = 8         # esp_image_segment_header_t
DESC_MAGIC = 0xABCD5432     # ESP_APP_DESC_MAGIC_WORD
DESC_VERSION_LEN = 32
DESC_NAME_LEN = 32


def esp_crc(data):
    return zlib.crc32(data, 0xFFFFFFFF) & 0xFFFFFFFF


def image_named(project):
    """An image whose app descriptor holds `project`, padded to 4 KB."""
    head = bytes([0xE9]) + bytes(IMAGE_HDR_LEN + SEGMENT_HDR_LEN - 1)
    desc = struct.pack("<II8s", DESC_MAGIC, 0, bytes(8))
    desc += b"1.0".ljust(DESC_VERSION_LEN, b"\x00")
    desc += project.encode().ljust(DESC_NAME_LEN, b"\x00")
    body = head + desc
    return body + bytes(4096 - len(body))


def parse_block(block):
    """Unpack a files block: (dest, [(name, len, crc, bytes)])."""
    magic, dest, count, reserved, total, crc = struct.unpack_from("<4sBBHII", block)
    assert magic == b"KFL1" and reserved == 0 and total == len(block)
    table = block[FL_HDR_LEN:FL_HDR_LEN + count * FL_ENTRY_LEN]
    assert crc == esp_crc(table)
    files = []
    at = FL_HDR_LEN + len(table)
    for n in range(count):
        raw, size, fcrc = struct.unpack_from(f"<{FL_ENTRY_NAME_LEN}sII", table,
                                             n * FL_ENTRY_LEN)
        data = block[at:at + size]
        at += size
        files.append((raw.rstrip(b"\x00").decode(), size, fcrc, data))
    assert at == len(block)
    return dest, files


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
        self.assertEqual(pkg[SHA_AT:SHA_AT + SHA_LEN], hashlib.sha256(self.image).digest())

    def test_name_of_16_bytes_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "x.kfw"
            src = Path(tmp) / "in.bin"
            src.write_bytes(self.image)
            run = subprocess.run(
                [sys.executable, str(TOOLS / "mkkfw.py"), "--target", "app",
                 "--name", "a" * 16, str(src), str(out)],
                capture_output=True, text=True)
            self.assertEqual(run.returncode, REFUSED)
            self.assertIn("a name must be under 16 bytes", run.stderr)
            self.assertFalse(out.exists())

    def test_appdata_sets_flag_1_and_puts_KAD1_after_the_header(self):
        body = json.dumps(APP_JSON, separators=(",", ":")).encode("ascii")
        pkg = mkkfw.build(self.image, TARGET_APP, "scope", False, (body, b""))
        (flags,) = struct.unpack_from("<H", pkg, FLAGS_AT)
        self.assertEqual(flags, FLAG_APPDATA)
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



class FilesBlockTest(unittest.TestCase):
    """The files block: a folder of files packed before the app-data block."""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = Path(self._tmp.name)
        self.data = self.tmp / "data"
        self.data.mkdir()
        self.image = image_named("scope")

    def tearDown(self):
        self._tmp.cleanup()

    def put(self, rel, content=b"x"):
        path = self.data / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content)

    def pack(self, *args, image=None):
        """Run the CLI; returns (run, output path)."""
        src = self.tmp / "in.bin"
        src.write_bytes(self.image if image is None else image)
        out = self.tmp / "out.kfw"
        run = subprocess.run([sys.executable, str(TOOLS / "mkkfw.py"),
                              "--target", "app", *args, str(src), str(out)],
                             capture_output=True, text=True)
        return run, out

    def refused(self, *args, image=None):
        """Run the CLI expecting a refusal; returns its one line of stderr."""
        run, out = self.pack(*args, image=image)
        self.assertEqual(run.returncode, REFUSED, run.stderr)
        self.assertEqual(len(run.stderr.strip().splitlines()), 1, run.stderr)
        self.assertFalse(out.exists())
        return run.stderr

    def test_a_folder_of_two_files_round_trips(self):
        self.put("one.txt", b"first file")
        self.put("levels/two.bin", bytes(range(256)))
        dest, files = parse_block(mkkfw.files_block(str(self.data), DEST_AUTO))
        self.assertEqual(dest, DEST_AUTO)
        self.assertEqual([(n, size, c) for n, size, c, _ in files],
                         [("levels/two.bin", 256, esp_crc(bytes(range(256)))),
                          ("one.txt", 10, esp_crc(b"first file"))])
        self.assertEqual([d for *_, d in files], [bytes(range(256)), b"first file"])

    def test_names_are_sorted_and_use_forward_slashes(self):
        for rel in ("c.txt", "B.txt", "sub/z.txt", "a.txt", "Sub2/a.txt"):
            self.put(rel)
        _, files = parse_block(mkkfw.files_block(str(self.data), DEST_AUTO))
        names = [n for n, *_ in files]
        self.assertEqual(names, ["a.txt", "B.txt", "c.txt", "sub/z.txt", "Sub2/a.txt"])

    def test_hidden_files_are_skipped(self):
        self.put("keep.txt")
        self.put(".DS_Store")
        self.put(".git/x")
        self.put("sub/.hidden")
        _, files = parse_block(mkkfw.files_block(str(self.data), DEST_AUTO))
        self.assertEqual([n for n, *_ in files], ["keep.txt"])

    def test_what_windows_and_macos_leave_in_folders_is_skipped(self):
        self.put("keep.txt")
        for litter in ("Thumbs.db", "desktop.ini", "__MACOSX/._keep.txt",
                       "sub/Thumbs.db", ".gitkeep", "sub/__MACOSX/x"):
            self.put(litter)
        _, files = parse_block(mkkfw.files_block(str(self.data), DEST_AUTO))
        self.assertEqual([n for n, *_ in files], ["keep.txt"])

    def test_hidden_is_decided_by_one_rule(self):
        for name in (".DS_Store", ".gitkeep", ".git", "Thumbs.db", "THUMBS.DB",
                     "desktop.ini", "Desktop.INI", "__MACOSX", "__macosx"):
            with self.subTest(name=name):
                self.assertTrue(mkkfw.is_hidden(name))
        for name in ("data.txt", "Thumbs.db.txt", "my.desktop.ini", "macosx", "a.b"):
            with self.subTest(name=name):
                self.assertFalse(mkkfw.is_hidden(name))

    def test_a_folder_of_only_hidden_files_gives_no_block(self):
        for litter in (".DS_Store", "Thumbs.db", "desktop.ini", "__MACOSX/._a.txt"):
            self.put(litter)
        self.assertEqual(mkkfw.files_block(str(self.data), DEST_AUTO), b"")

    def test_without_files_the_bare_option_writes_the_image_as_it_is(self):
        self.put("Thumbs.db")
        self.put(".DS_Store")
        missing = self.tmp / "nothing-here"
        for folder in (self.data, missing):
            with self.subTest(folder=folder.name):
                run, out = self.pack("--files", str(folder), "--bare-without-files")
                self.assertEqual(run.returncode, 0, run.stderr)
                self.assertEqual(out.read_bytes(), self.image)

    def test_with_files_the_bare_option_still_packs(self):
        self.put("one.txt")
        run, out = self.pack("--files", str(self.data), "--bare-without-files")
        self.assertEqual(run.returncode, 0, run.stderr)
        pkg = out.read_bytes()
        self.assertEqual(pkg[:4], b"KFW1")
        (flags,) = struct.unpack_from("<H", pkg, FLAGS_AT)
        self.assertEqual(flags, FLAG_FILES)

    def test_the_bare_option_needs_files(self):
        self.refused("--bare-without-files")

    def test_the_ceiling_holds_for_a_bare_image_too(self):
        err = self.refused("--files", str(self.tmp / "none"), "--bare-without-files",
                           "--ceiling", str(len(self.image) - 3))
        self.assertIn("3 bytes over", err)

    def test_a_data_path_that_is_a_file_is_refused(self):
        self.data.rmdir()
        self.data.write_bytes(b"x")
        for what in ("sketch", "project"):
            with self.subTest(what=what):
                err = self.refused("--files", str(self.data), "--bare-without-files",
                                   "--what", what)
                self.assertEqual(err.strip(), f"a file named data is in the {what} "
                                              "folder; data must be a folder")

    def test_the_data_folder_is_found_in_any_case(self):
        self.data.rmdir()
        upper = self.tmp / "Data"
        upper.mkdir()
        (upper / "one.txt").write_bytes(b"hello")
        self.assertEqual(mkkfw.find_folder(str(self.data)), str(upper))
        run, out = self.pack("--files", str(self.data), "--bare-without-files")
        self.assertEqual(run.returncode, 0, run.stderr)
        (flags,) = struct.unpack_from("<H", out.read_bytes(), FLAGS_AT)
        self.assertEqual(flags, FLAG_FILES)

    def test_a_folder_not_there_is_found_in_no_case(self):
        self.assertEqual(mkkfw.find_folder(str(self.tmp / "none")), "")
        self.assertEqual(mkkfw.find_folder(str(self.tmp / "no" / "data")), "")

    def list_run(self, *args):
        return subprocess.run([sys.executable, str(TOOLS / "mkkfw.py"), "--target", "app",
                               "--list", *args], capture_output=True)

    def test_list_prints_the_files_packed_and_writes_nothing(self):
        self.put("b.txt")
        self.put("sub/\u00f1.txt")
        self.put(".DS_Store")
        run = self.list_run("--files", str(self.data))
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertEqual(run.stdout.decode("utf-8").splitlines(),
                         [str(self.data / "b.txt"), str(self.data / "sub" / "\u00f1.txt")])
        self.assertEqual(sorted(p.name for p in self.tmp.iterdir()), ["data"])

    def test_list_prints_nothing_without_files_to_pack(self):
        self.put(".DS_Store")
        for folder in (self.data, self.tmp / "none"):
            with self.subTest(folder=folder.name):
                run = self.list_run("--files", str(folder))
                self.assertEqual(run.returncode, 0, run.stderr)
                self.assertEqual(run.stdout, b"")

    def test_list_refuses_what_packing_refuses(self):
        self.put("a/b/c.txt")
        run = self.list_run("--files", str(self.data))
        self.assertEqual(run.returncode, REFUSED)
        self.assertIn(b"a/b", run.stderr)
        self.assertEqual(self.list_run().returncode, REFUSED)

    def test_list_refuses_names_that_split_a_build_list(self):
        for ch in ";[]":
            with self.subTest(ch=ch):
                name = f"a{ch}b.txt"
                self.put(name)
                run = self.list_run("--files", str(self.data))
                self.assertEqual(run.returncode, REFUSED)
                self.assertIn(f"{name}: the build cannot carry a name that "
                              f"holds {ch}: rename it", run.stderr.decode("utf-8"))
                (self.data / name).unlink()

    def test_without_list_an_input_and_an_output_are_needed(self):
        run = subprocess.run([sys.executable, str(TOOLS / "mkkfw.py"), "--target", "app"],
                             capture_output=True, text=True)
        self.assertEqual(run.returncode, REFUSED)
        self.assertEqual(len(run.stderr.strip().splitlines()), 1)

    def test_two_data_folders_differing_in_case_are_refused(self):
        with mock.patch.object(mkkfw.os, "listdir", return_value=["data", "Data", "x"]):
            with self.assertRaises(ValueError) as caught:
                mkkfw.find_folder(str(self.data))
        self.assertIn("Data and data", str(caught.exception))
        self.assertIn("keep one", str(caught.exception))

    def test_a_name_other_than_the_project_name_is_refused_with_files(self):
        self.put("one.txt")
        err = self.refused("--files", str(self.data), "--name", "other")
        self.assertIn("other", err)
        self.assertIn("scope", err)
        run, out = self.pack("--files", str(self.data), "--name", "scope")
        self.assertEqual(run.returncode, 0, run.stderr)
        pkg = out.read_bytes()
        self.assertEqual(pkg[NAME_AT:NAME_AT + NAME_LEN], b"scope".ljust(NAME_LEN, b"\x00"))

    def test_a_renamed_package_without_files_is_still_packed(self):
        run, _ = self.pack("--name", "other")
        self.assertEqual(run.returncode, 0, run.stderr)

    def test_refusals_a_sketch_can_meet_speak_plainly(self):
        """What the IDE shows names no block, flag, header, FAT or ceiling."""
        cases = {
            "65 files": [f"f{n:02d}.txt" for n in range(FL_MAX_FILES + 1)],
            "too deep": ["a/b/c.txt"],
            "bad character": ["a:b.png"],
            "trailing dot": ["trailing."],
            "long name": ["sub/" + "n" * mkkfw.FL_NAME_MAX],
        }
        jargon = ("block", "flag", "header", "FAT", "ceiling", "descriptor")
        for what, names in cases.items():
            with self.subTest(what=what):
                for old in sorted(self.data.rglob("*"), reverse=True):
                    if old.is_dir():
                        old.rmdir()
                    else:
                        old.unlink()
                for name in names:
                    self.put(name)
                err = self.refused("--files", str(self.data), "--bare-without-files")
                for word in jargon:
                    self.assertNotIn(word, err)
        for old in sorted(self.data.rglob("*"), reverse=True):
            if old.is_dir():
                old.rmdir()
            else:
                old.unlink()
        self.put("big.bin", bytes(FL_MAX_BYTES))
        for args in (["--files", str(self.data)],
                     ["--files", str(self.tmp / "none"), "--bare-without-files",
                      "--ceiling", "10"]):
            with self.subTest(args=args[-1]):
                err = self.refused(*args)
                for word in jargon:
                    self.assertNotIn(word, err)
        err = self.refused("--files", str(self.data), image=image_named("p" * 16))
        for word in jargon:
            self.assertNotIn(word, err)
        # Two names that differ only in case cannot both exist on this disk.
        listed = [("a.txt", str(self.data / "big.bin")), ("A.txt", str(self.data / "big.bin"))]
        with mock.patch.object(mkkfw, "_collect", return_value=listed):
            with self.assertRaises(ValueError) as caught:
                mkkfw.files_block(str(self.data), DEST_AUTO)
        for word in jargon:
            self.assertNotIn(word, str(caught.exception))

    def test_an_empty_folder_gives_no_block_and_no_flag(self):
        self.put(".DS_Store")
        self.assertEqual(mkkfw.files_block(str(self.data), DEST_AUTO), b"")
        run, out = self.pack("--files", str(self.data))
        self.assertEqual(run.returncode, 0, run.stderr)
        pkg = out.read_bytes()
        (flags,) = struct.unpack_from("<H", pkg, FLAGS_AT)
        self.assertEqual(flags, 0)
        self.assertEqual(len(pkg), HEADER_LEN + len(zlib.compress(self.image, 9)))

    def test_65_files_are_refused_naming_the_count(self):
        for n in range(FL_MAX_FILES + 1):
            self.put(f"f{n:02d}.txt")
        err = self.refused("--files", str(self.data))
        self.assertIn("65 files", err)
        self.assertIn(str(FL_MAX_FILES), err)

    def test_a_block_over_4_MiB_is_refused_with_the_bytes_over(self):
        self.put("big.bin", bytes(FL_MAX_BYTES))
        over = FL_HDR_LEN + FL_ENTRY_LEN
        err = self.refused("--files", str(self.data))
        self.assertIn(f"{over} bytes over", err)

    def test_a_name_over_the_limit_is_refused_naming_the_file(self):
        name = "n" * (mkkfw.FL_NAME_MAX - len("sub/") + 1)
        self.put("sub/" + name)
        err = self.refused("--files", str(self.data))
        self.assertIn("sub/" + name, err)
        self.assertIn(str(mkkfw.FL_NAME_MAX), err)

    def test_a_long_name_is_counted_in_characters_only_when_plain(self):
        plain = mkkfw._long_name("sub/" + "n" * 31, 35)
        self.assertIn("35 characters with its folder, 1 too many", plain)
        accented = "sub/" + "\u00f1" * 16
        size = len(accented.encode("utf-8"))
        words = mkkfw._long_name(accented, size)
        self.assertNotIn(f"the name is {size} characters", words)
        self.assertIn(f"room of {size} plain characters", words)
        self.assertIn("two or more", words)

    def test_a_long_non_ascii_name_is_refused_naming_the_file(self):
        name = "\u00e9" * 18
        self.put(name)
        err = self.refused("--files", str(self.data))
        self.assertIn(name, err)
        self.assertIn("too long", err)

    def test_nothing_printed_fails_to_encode(self):
        """A console that cannot show a letter gets it replaced, not a failure."""
        self.put("one.txt")
        src = self.tmp / "in.bin"
        src.write_bytes(self.image)
        env = dict(os.environ, PYTHONIOENCODING="ascii")
        for out_name, args in (("\u00f1and\u00fa.kfw", ["--files", str(self.data)]),
                               ("\u00f1.bin", ["--files", str(self.tmp / "none"),
                                                "--bare-without-files"])):
            with self.subTest(out=out_name):
                out = self.tmp / out_name
                run = subprocess.run([sys.executable, str(TOOLS / "mkkfw.py"),
                                      "--target", "app", *args, str(src), str(out)],
                                     capture_output=True, env=env)
                self.assertEqual(run.returncode, 0, run.stderr)
                self.assertTrue(out.exists())
                self.assertIn(b"?", run.stdout)
        self.put("\u00e9" * 18)
        run = subprocess.run([sys.executable, str(TOOLS / "mkkfw.py"), "--target", "app",
                              "--files", str(self.data), str(src), str(self.tmp / "x.kfw")],
                             capture_output=True, env=env)
        self.assertEqual(run.returncode, REFUSED, run.stderr)
        self.assertEqual(len(run.stderr.strip().splitlines()), 1)

    def test_a_name_at_the_limit_is_packed(self):
        name = "sub/" + "n" * (mkkfw.FL_NAME_MAX - len("sub/"))
        self.put(name)
        _, files = parse_block(mkkfw.files_block(str(self.data), DEST_AUTO))
        self.assertEqual([n for n, *_ in files], [name])

    def test_a_folder_two_levels_deep_is_refused_naming_it(self):
        self.put("a/b/c.txt")
        err = self.refused("--files", str(self.data))
        self.assertIn("a/b", err)

    def test_a_name_FAT_refuses_is_refused(self):
        for bad in ("a:b.png", "con?.txt", "trailing."):
            with self.subTest(bad=bad):
                for old in self.data.iterdir():
                    old.unlink()
                self.put(bad)
                err = self.refused("--files", str(self.data))
                self.assertIn(bad, err)

    def test_a_name_a_cmake_list_splits_is_refused_in_one_line(self):
        for bad in ("a;b.txt", "lv[1].bin", "x]y.txt"):
            with self.subTest(bad=bad):
                for old in self.data.iterdir():
                    old.unlink()
                self.put(bad)
                err = self.refused("--files", str(self.data))
                self.assertIn(bad, err)
                self.assertIn("rename it", err)

    def test_a_parent_folder_that_cannot_be_read_is_refused(self):
        denied = PermissionError(13, "Permission denied")
        with mock.patch.object(mkkfw.os, "listdir", side_effect=denied):
            with self.assertRaises(ValueError) as caught:
                mkkfw.find_folder(str(self.data))
        self.assertIn("cannot read", str(caught.exception))
        self.assertIn("Permission denied", str(caught.exception))

    def test_names_that_differ_only_in_case_collide(self):
        cases = ((["A.txt", "a.txt"], "A.txt and a.txt"),
                 (["Sub/x", "sub/x"], "Sub/x and sub/x"),
                 (["docs", "DOCS/a.txt"], "docs and DOCS/"),
                 (["DOCS/a.txt", "docs"], "DOCS/ and docs"))
        for names, clash in cases:
            with self.subTest(names=names):
                self.assertEqual(mkkfw.fat_collision(names), clash)

    def test_names_FAT_tells_apart_do_not_collide(self):
        self.assertEqual(mkkfw.fat_collision(["a.txt", "b.txt", "Sub/a.txt",
                                              "Sub/b.txt", "sub2/a.txt"]), "")

    def test_a_case_collision_is_refused_naming_both(self):
        self.put("docs")
        self.put("Sub/x")
        listed = [("docs", str(self.data / "docs")),
                  ("DOCS/a.txt", str(self.data / "Sub" / "x"))]
        with mock.patch.object(mkkfw, "_collect", return_value=listed):
            with self.assertRaises(ValueError) as caught:
                mkkfw.files_block(str(self.data), DEST_AUTO)
        self.assertIn("DOCS/ and docs", str(caught.exception))

    def test_a_name_goes_before_the_ones_that_extend_it_in_any_case(self):
        for rel in ("A.bak", "a", "B", "b.tmp"):
            self.put(rel)
        _, files = parse_block(mkkfw.files_block(str(self.data), DEST_AUTO))
        self.assertEqual([n for n, *_ in files], ["a", "A.bak", "B", "b.tmp"])

    def test_a_symlink_is_refused_naming_it(self):
        self.put("real.txt")
        (self.data / "link.txt").symlink_to(self.data / "real.txt")
        err = self.refused("--files", str(self.data))
        self.assertIn("link.txt", err)

    def test_a_project_name_of_16_characters_is_refused_with_files_and_accepted_without(self):
        self.put("one.txt")
        image = image_named("p" * 16)
        err = self.refused("--files", str(self.data), image=image)
        self.assertIn("p" * 16, err)
        self.assertIn("rename the sketch to 15 characters or fewer",
                      self.refused("--files", str(self.data), "--what", "sketch",
                                   image=image))
        self.assertIn("the project's name", err)
        self.assertIn("name the project in 15 characters or fewer", err)
        self.assertIn("project() in CMakeLists.txt", err)
        run, out = self.pack(image=image)
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertTrue(out.exists())

    def test_an_image_with_no_descriptor_is_refused_with_files(self):
        self.put("one.txt")
        with self.assertRaises(ValueError):
            mkkfw.project_name(bytes([0xE9]) + bytes(4095))
        err = self.refused("--files", str(self.data), image=bytes([0xE9]) + bytes(4095))
        self.assertIn("descriptor", err)

    def test_the_header_name_is_the_images_project_name(self):
        self.put("one.txt")
        self.assertEqual(mkkfw.project_name(self.image), "scope")
        run, out = self.pack("--files", str(self.data))
        self.assertEqual(run.returncode, 0, run.stderr)
        pkg = out.read_bytes()
        self.assertEqual(pkg[NAME_AT:NAME_AT + NAME_LEN], b"scope".ljust(NAME_LEN, b"\x00"))

    def test_the_ceiling_refuses_a_package_over_it_by_n_bytes(self):
        self.put("one.txt", bytes(1000))
        run, out = self.pack("--files", str(self.data))
        self.assertEqual(run.returncode, 0, run.stderr)
        size = len(out.read_bytes())
        err = self.refused("--files", str(self.data), "--ceiling", str(size - 7))
        self.assertIn("7 bytes over", err)
        run, out = self.pack("--files", str(self.data), "--ceiling", str(size))
        self.assertEqual(run.returncode, 0, run.stderr)

    def test_a_refusal_removes_an_earlier_package(self):
        self.put("one.txt")
        run, out = self.pack("--files", str(self.data))
        self.assertTrue(out.exists())
        self.put("a/b/c.txt")
        self.refused("--files", str(self.data))

    def test_an_output_over_its_input_is_refused_and_the_input_survives(self):
        src = self.tmp / "in.bin"
        src.write_bytes(self.image)
        alias = self.tmp / "alias.bin"
        alias.symlink_to(src)
        for out in (src, alias):
            with self.subTest(out=out.name):
                run = subprocess.run([sys.executable, str(TOOLS / "mkkfw.py"),
                                      "--target", "app", str(src), str(out)],
                                     capture_output=True, text=True)
                self.assertEqual(run.returncode, REFUSED, run.stderr)
                self.assertEqual(len(run.stderr.strip().splitlines()), 1)
                self.assertEqual(src.read_bytes(), self.image)

    def test_dest_sd_writes_1_and_flash_writes_2(self):
        self.put("one.txt")
        for word, value in (("auto", DEST_AUTO), ("sd", DEST_SD), ("flash", DEST_FLASH)):
            with self.subTest(dest=word):
                run, out = self.pack("--files", str(self.data), "--dest", word,
                                     "--no-compress")
                self.assertEqual(run.returncode, 0, run.stderr)
                pkg = out.read_bytes()
                dest, _ = parse_block(pkg[HEADER_LEN:len(pkg) - len(self.image)])
                self.assertEqual(dest, value)

    def test_flags_are_3_with_appdata_and_files(self):
        self.put("one.txt", b"hello")
        body = json.dumps(APP_JSON, separators=(",", ":")).encode("ascii")
        files = mkkfw.files_block(str(self.data), DEST_AUTO)
        pkg = mkkfw.build(self.image, TARGET_APP, "scope", False, (body, b""), files)
        (flags,) = struct.unpack_from("<H", pkg, FLAGS_AT)
        self.assertEqual(flags, FLAG_APPDATA | FLAG_FILES)
        ad = mkkfw.appdata_block(body, b"")
        self.assertEqual(pkg[HEADER_LEN:HEADER_LEN + len(files)], files)
        self.assertEqual(pkg[HEADER_LEN + len(files):HEADER_LEN + len(files) + len(ad)], ad)
        self.assertEqual(pkg[HEADER_LEN + len(files) + len(ad):], self.image)

    def test_files_need_target_app(self):
        self.put("one.txt")
        files = mkkfw.files_block(str(self.data), DEST_AUTO)
        with self.assertRaises(ValueError):
            mkkfw.build(self.image, 0, "", False, None, files)



KFW_H = TOOLS.parent.parent / "kdrv" / "apps" / "include" / "kdrv_kfw.h"


def header_defines(path: Path) -> dict:
    """Return {name: int} for every #define in `path` whose value is a C
    integer literal or a product of them, its U and parentheses stripped."""
    found = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        words = line.split(None, 2)
        if len(words) < 3 or words[0] != "#define":
            continue
        value = words[2].split("/*")[0].strip()
        bare = value.replace("U", "").replace("(", "").replace(")", "")
        if not bare or any(c not in "0123456789xXabcdefABCDEF* " for c in bare):
            continue
        product = 1
        for term in bare.split("*"):
            product *= int(term.strip(), 0)
        found[words[1]] = product
    return found


class HeaderTiesTest(unittest.TestCase):
    """The packer's FL_* values are the board's KFW_FL_* ones."""

    def test_the_packer_reads_the_files_block_as_the_board_does(self):
        h = header_defines(KFW_H)
        pairs = {
            "KFW_FL_HDR_LEN": mkkfw.FL_HDR_LEN,
            "KFW_FL_ENTRY_LEN": mkkfw.FL_ENTRY_LEN,
            "KFW_FL_NAME_BYTES": mkkfw.FL_ENTRY_NAME_LEN,
            "KFW_FL_FILES_MAX": mkkfw.FL_MAX_FILES,
            "KFW_FL_BYTES_MAX": mkkfw.FL_MAX_BYTES,
            "KFW_FL_NAME_MAX": mkkfw.FL_NAME_MAX,
            "KFW_FLAG_FILES": mkkfw.FLAG_FILES,
            "KFW_FL_MAGIC": struct.unpack("<I", mkkfw.FL_MAGIC)[0],
        }
        for name, packer in pairs.items():
            with self.subTest(name=name):
                self.assertIn(name, h)
                self.assertEqual(h[name], packer)


if __name__ == "__main__":
    unittest.main()
