#!/usr/bin/env python3
"""Tests for arduino/boards.txt: the board's name, its esptool lines for Upload, Burn Bootloader and Upload
Using Programmer, the spec file every compile line is handed, and the Files go to menu with the hook that
sends a sketch's data folder.

    python3 -m unittest discover -s arduino/tools/tests

Needs nothing installed: it reads arduino/boards.txt as the package ships it.
The platform's own recipes for those two menu actions erase the whole chip
and write the sketch at 0x10000, over kodeOS; the board's lines take their
place. The libraries' C and C++ flags leave the instruction set to
flags/arch.specs, so a compile line without that file builds for another chip. After the core's own
post-objcopy hooks the board's runs the packer, which writes the upload file: the package when the
sketch's data/ holds a file to send, the bare image otherwise.
"""
import re
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True
BOARDS = Path(__file__).resolve().parent.parent.parent / "boards.txt"

NAME_KEY = "kodedot.name"
DEFINES_KEY = "kodedot.build.defines"
# The spec file as the compile line names it: one quoted word, under the libraries' own folder.
ARCH_SPECS_WORD = '"-specs={compiler.sdk.path}/flags/arch.specs"'
ERASE_KEY = "kodedot.tools.esptool_py.erase.pattern_args"
PROGRAM_KEY = "kodedot.tools.esptool_py.program.pattern_args"
UPLOAD_KEY = "kodedot.tools.esptool_py_app_only.upload.pattern_args"
UPLOAD_FILE = '"{build.path}/{build.project_name}.upload.bin"'
FILES_MENU = "KodeFiles"
FILES_CHOICES = [("auto", "Automatic"), ("sd", "SD card"), ("flash", "Internal memory")]
# The core's post-objcopy hooks are numbered 1 to 5; arduino-cli runs hooks in the string order of their keys.
CORE_LAST_POSTOBJCOPY = 5
POSTOBJCOPY = re.compile(r"^kodedot\.recipe\.hooks\.objcopy\.postobjcopy\.(\d+)\.pattern$")
PACKER = 'python3 "{runtime.platform.path}/tools/mkkfw.py"'
PACKER_WINDOWS = '"{runtime.platform.path}\\tools\\mkkfw.exe"'
# The mailbox's size: the longest image or package an upload may write.
MAILBOX_CEILING = "6287360"
# A flash address written as a number, not as a property of the build.
LITERAL_ADDRESS = re.compile(r"(?<![\w{.])0x[0-9A-Fa-f]+\b")
# write-flash's options that take a value; every other option is a flag.
WRITE_FLASH_VALUED = ("--flash-mode", "--flash-freq", "--flash-size", "--spi-connection")


def read_boards(path):
    """The key=value lines of a boards.txt, comments and blank lines left out."""
    lines = {}
    for line in path.read_text().splitlines():
        text = line.strip()
        if text and not text.startswith("#") and "=" in text:
            key, value = text.split("=", 1)
            lines[key] = value
    return lines


class Boards(unittest.TestCase):
    def setUp(self):
        self.lines = read_boards(BOARDS)

    def value(self, key):
        """The value of a key, the test failing by name when boards.txt lacks it."""
        self.assertTrue(key in self.lines, f"boards.txt has no {key}")
        return self.lines[key]

    def test_both_menu_actions_have_the_boards_own_line(self):
        for key in (ERASE_KEY, PROGRAM_KEY):
            with self.subTest(key=key):
                self.value(key)

    def written(self, key):
        """write-flash's address and file words of an esptool line, in order."""
        words = self.value(key).split()
        self.assertEqual(1, words.count("write-flash"))
        after = words[words.index("write-flash") + 1:]
        pairs = []
        valued = False
        for word in after:
            if valued:
                valued = False
            elif word in WRITE_FLASH_VALUED:
                valued = True
            elif not word.startswith("-") and not word.startswith("{upload."):
                pairs.append(word)
        return pairs

    def test_the_program_line_writes_the_upload_file_at_the_flash_offset(self):
        """write-flash's address and file pairs are one: the flash offset and the upload file."""
        self.assertEqual(["{build.flash_offset}", UPLOAD_FILE], self.written(PROGRAM_KEY))

    def test_the_upload_line_writes_the_upload_file_at_the_mailbox_offset(self):
        self.assertEqual(["{build.flash_offset}", UPLOAD_FILE], self.written(UPLOAD_KEY))

    def hook(self):
        """(number, pattern) of the board's post-objcopy hooks."""
        found = [(int(m.group(1)), text) for key, text in self.lines.items()
                 for m in [POSTOBJCOPY.match(key)] if m and text]
        self.assertEqual(1, len(found), found)
        return found[0]

    def test_the_files_menu_has_three_choices_and_automatic_is_first(self):
        self.assertEqual("Files go to", self.value(f"menu.{FILES_MENU}"))
        prefix = f"kodedot.menu.{FILES_MENU}."
        choices = [(key[len(prefix):], text) for key, text in self.lines.items()
                   if key.startswith(prefix) and "." not in key[len(prefix):]]
        self.assertEqual(FILES_CHOICES, choices)

    def test_each_choice_sets_the_destination_word(self):
        for word, _ in FILES_CHOICES:
            with self.subTest(word=word):
                self.assertEqual(word, self.value(f"kodedot.menu.{FILES_MENU}.{word}.build.kode_files_dest"))

    def test_the_hook_runs_after_the_cores_hooks_and_names_the_packer(self):
        number, pattern = self.hook()
        self.assertGreater(number, CORE_LAST_POSTOBJCOPY)
        # String order is run order: a one-digit number past the core's is run after all of them.
        self.assertGreater(str(number), str(CORE_LAST_POSTOBJCOPY))
        self.assertTrue(pattern.startswith(PACKER + " "), pattern)
        for word in ('--files "{build.source.path}/data"', "--dest {build.kode_files_dest}",
                     "--bare-without-files", "--what sketch", '"{build.path}/{build.project_name}.bin"', UPLOAD_FILE):
            self.assertIn(word, pattern)
        self.assertTrue(pattern.endswith(" " + UPLOAD_FILE), pattern)

    def test_the_hook_has_a_windows_line(self):
        number, pattern = self.hook()
        key = f"kodedot.recipe.hooks.objcopy.postobjcopy.{number}.pattern.windows"
        windows = self.value(key)
        self.assertTrue(windows.startswith(PACKER_WINDOWS + " "), windows)
        args = pattern[len(PACKER):].replace("/", "\\")
        self.assertEqual(args, windows[len(PACKER_WINDOWS):])

    def test_the_ceiling_passed_is_the_mailboxs_6287360(self):
        """One source: the hook passes upload.maximum_size, which is the mailbox's size."""
        _, pattern = self.hook()
        self.assertIn("--ceiling {upload.maximum_size}", pattern)
        self.assertNotIn(MAILBOX_CEILING, pattern)
        self.assertEqual(MAILBOX_CEILING, self.value("kodedot.upload.maximum_size"))

    def test_the_erase_line_writes_nothing(self):
        self.assertNotIn("write-flash", self.value(ERASE_KEY))

    def test_no_line_erases_the_chip(self):
        for key in (ERASE_KEY, PROGRAM_KEY, UPLOAD_KEY):
            with self.subTest(key=key):
                text = self.value(key)
                self.assertNotIn("erase-flash", text)
                self.assertNotIn("erase-region", text)

    def test_no_line_names_a_literal_address(self):
        for key in (ERASE_KEY, PROGRAM_KEY, UPLOAD_KEY):
            with self.subTest(key=key):
                text = self.value(key)
                self.assertIsNone(LITERAL_ADDRESS.search(text), text)

    def test_the_flash_offset_is_the_mailbox(self):
        self.assertEqual("0x1A00000", self.value("kodedot.build.flash_offset"))

    def test_the_board_carries_the_products_name(self):
        self.assertEqual("Kode Dot", self.value(NAME_KEY))

    def test_every_compile_line_is_handed_the_spec_file(self):
        """build.defines reaches the C, C++ and assembly recipes through the platform's build.extra_flags."""
        self.assertEqual(1, self.value(DEFINES_KEY).count(ARCH_SPECS_WORD))

    def test_no_line_chooses_the_instruction_set_itself(self):
        for key, text in self.lines.items():
            with self.subTest(key=key):
                self.assertIsNone(re.search(r"(?<![\w-])-m(?:arch|abi|tune)=", text), text)


if __name__ == "__main__":
    unittest.main()
