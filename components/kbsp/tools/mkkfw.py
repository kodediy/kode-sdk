#!/usr/bin/env python3
"""Wrap an ESP-IDF image in a Kode firmware container.

The header is 72 bytes, little-endian, and everything in it describes the
*decompressed* image rather than the payload that carries it. That is
deliberate on both counts:

  - the region allocator on the board needs the decompressed length before
    it writes the first byte, and Content-Length over HTTP describes the
    compressed payload instead;
  - the SHA-256 is of the image, because the image is the thing that has to
    be right. A digest of the payload would be satisfied by a correct
    transfer of a corrupt file.

Layout:

    0x00  4   magic "KFW1"
    0x04  2   header version (1)
    0x06  2   header length (72)
    0x08  1   target: 0 os, 1 app, 2 c5
    0x09  1   compression: 0 none, 1 deflate
    0x0A  2   flags: bit 0 = an app-data block follows this header,
              bit 1 = a files block follows it, before the app-data
              block (both target app only), every other bit reserved, zero
    0x0C  4   payload length, the bytes that follow this header
    0x10  4   image length, after decompression
    0x14  32  SHA-256 of the decompressed image
    0x34  4   CRC32 of bytes 0x00..0x33
    0x38  16  name, NUL-padded; empty unless target is app

With flags bit 0 (`--appdata DIR`, target app only) the app's metadata
travels after the header (and after the files block when there is one),
before the payload, uncompressed. It seals
itself, so the image SHA-256 and the header CRC cover what they always did,
and `payload length` still counts the payload alone:

    0x00  4   magic "KAD1"
    0x04  2   json_len, 1..1024
    0x06  2   icon_len, 0 or 12288 (one 64x64 RGB565 + A8 icon.k64)
    0x08  4   CRC32 of the json_len + icon_len bytes that follow (the
              header's flavour, see esp_crc32)
    0x0C  json_len bytes of app.json, exactly as the board will store it
    ...   icon_len bytes of icon.k64

The sizes and offsets are KFW_AD_* in components/kdrv/apps/include/
kdrv_kfw.h; the board checks the block with the parser the folder's reader
uses, and validate() in kappdata.py is that parser's host twin.

With flags bit 1 (`--files DIR`, target app only) the files of DIR travel
right after the header, before the app-data block and the payload,
uncompressed: the board learns the files' size from the first chunk it
reads. `payload length` does not count it either; the block states its own
length:

    0x00  4   magic "KFL1"
    0x04  1   dest: 0 automatic, 1 the card, 2 the internal memory
    0x05  1   count, 1..64 files
    0x06  2   reserved, zero
    0x08  4   total length of the block, this header included, at most 4 MiB
    0x0C  4   CRC32 (esp_crc32) of the table that follows
    0x10  48 bytes per file, in table order:
              0x00  40  name, relative, `/` between a subfolder and the file,
                        NUL-padded, at most FL_NAME_MAX bytes
              0x28  4   length of the file
              0x2C  4   CRC32 (esp_crc32) of the file
    ...   the files' bytes, one after the other, in table order

The table is sorted bytewise by name. A name has one subfolder at most and
only characters FAT takes; hidden files and folders (is_hidden(): a name
starting with a dot, and what Windows and macOS leave in folders) are left
out. A folder with nothing to pack gives no block and no flag; with
`--bare-without-files` it gives the input image as it is instead, and so
does a folder that is not there. The folder's last word is found in any
case (`--files sketch/data` finds `Data/` or `DATA/`), as the board's path
word is; two folders whose names differ only in case are refused. With files
the header's name is the image's project name, which `--name` may repeat and
may not change, and it is at most NAME_WITH_FILES_MAX characters. The sizes
are KFW_FL_* in kdrv_kfw.h. With `--list` the packer prints the path of
every file the folder would give, by the same rules, and writes nothing: a
build system reads it to know what the package depends on.

Every refusal is one line on stderr and exit status RC_REFUSED. A refusal an
app's data folder can meet is worded for someone who knows only that folder:
it names the file and what to change, not the container, and calls the app
what `--what` says it is, a sketch or a project. Nothing the packer prints
can fail to encode: what the console cannot show is replaced.
"""
import argparse
import hashlib
import json
import os
import struct
import sys
import zlib

import kappdata

MAGIC = b"KFW1"
HDR_VERSION = 1
HDR_LEN = 72
NAME_MAX = 16
ESP_IMAGE_MAGIC = 0xE9
TARGETS = {"os": 0, "app": 1, "c5": 2}
FLAG_APPDATA = 0x0001       # flags bit 0: an app-data block follows the header
FLAG_FILES = 0x0002         # flags bit 1: a files block follows it
AD_MAGIC = b"KAD1"          # the block's own magic
AD_HDR_LEN = 12             # magic, json_len, icon_len, crc
AD_JSON_MAX = 1024          # KFW_AD_JSON_MAX: the longest app.json a block carries
AD_ICON_LEN = kappdata.K64_BYTES   # KFW_AD_ICON_LEN: the one icon size, 12288
AD_ICON_NAME = "icon.k64"   # what the icon key reads once an icon is packed
FL_MAGIC = b"KFL1"          # the files block's magic
FL_HDR_LEN = 16             # magic, dest, count, reserved, total_len, crc
FL_ENTRY_LEN = 48           # name, len, crc
FL_ENTRY_NAME_LEN = 40      # the name field, NUL-padded
FL_MAX_FILES = 64           # KFW_FL_FILES_MAX
FL_MAX_BYTES = 4194304      # KFW_FL_BYTES_MAX: the whole block, 4 MiB
FL_NAME_MAX = 34            # KFW_FL_NAME_MAX: bytes of a name, subfolder included
FL_MAX_DEPTH = 2            # a subfolder and its file, no deeper
FL_FAT_REFUSED = '\\/:*?"<>|'   # characters a FAT name never holds
FL_LIST_REFUSED = ";[]"     # characters a CMake list splits or escapes on,
                            # so a name holding one never reaches the build
FL_CTRL_END = 0x20          # characters below this are control characters
FL_DEL = 0x7F               # and so is DEL
HIDDEN_NAMES = ("thumbs.db", "desktop.ini", "__macosx")   # what Windows and
                            # macOS leave in folders, compared case-folded
DESTS = {"auto": 0, "sd": 1, "flash": 2}
NAME_WITH_FILES_MAX = 15    # the longest project name whose files have a folder
RC_REFUSED = 2              # the exit status of every refusal
WHATS = ("project", "sketch")   # what an app is called in a refusal
DESC_OFFSET = 32            # esp_app_desc_t: after the image header and the
                            # first segment's header (24 + 8 bytes)
DESC_MAGIC = 0xABCD5432     # ESP_APP_DESC_MAGIC_WORD
DESC_NAME_OFFSET = 48       # project_name[32]: after magic, secure_version,
                            # 8 reserved bytes and version[32]
DESC_NAME_LEN = 32


def esp_crc32(data: bytes) -> int:
    """The CRC32 the board computes, which is not zlib's default.

    kdrv_kfw.c seals the header with esp_rom_crc32_le(UINT32_MAX, ...). The
    ROM routine inverts the seed it is given, so passing ~0 starts the raw
    CRC at 0 - where zlib's default starts it at ~0. Passing 0xFFFFFFFF as
    zlib's running value is what reproduces it. Getting this wrong produces
    a tool and a test that agree with each other and with nothing on the
    board, which is exactly how it was found.
    """
    return zlib.crc32(data, 0xFFFFFFFF) & 0xFFFFFFFF


def appdata_block(json_bytes: bytes, icon: bytes) -> bytes:
    """Return the app-data block for an app.json and an icon (maybe empty).

    The sizes are checked against what the board accepts, so a block that
    leaves here is one the decoder keeps rather than drops.
    """
    if not 0 < len(json_bytes) <= AD_JSON_MAX:
        raise ValueError(f"app.json: {len(json_bytes)} bytes once written, "
                         f"must be 1..{AD_JSON_MAX}")
    if len(icon) not in (0, AD_ICON_LEN):
        raise ValueError(f"icon: {len(icon)} bytes, must be 0 or {AD_ICON_LEN}")
    body = json_bytes + icon
    head = struct.pack("<4sHHI", AD_MAGIC, len(json_bytes), len(icon),
                       esp_crc32(body))
    if len(head) != AD_HDR_LEN:
        raise AssertionError(f"block header is {len(head)} bytes, "
                             f"must be {AD_HDR_LEN}")
    return head + body


def load_appdata(folder: str) -> tuple:
    """Read `folder` the way `kcli appdata put` does: (app.json bytes, icon).

    Raises ValueError naming the field that the board would refuse. The icon
    comes back empty when the folder has none.
    """
    path = os.path.join(folder, "app.json")
    try:
        with open(path, "rb") as fh:
            obj = kappdata.validate(json.loads(fh.read()))
    except OSError as exc:
        raise ValueError(f"cannot read {path}: {exc}") from exc
    except json.JSONDecodeError as exc:
        raise ValueError(f"{path}: {exc}") from exc

    icon = b""
    icon_path = kappdata.find_icon(folder, obj)
    if icon_path:
        try:
            icon = kappdata.to_k64(icon_path)
        except ImportError as exc:
            raise ValueError(f"icon: {icon_path} needs Pillow "
                             "(python3 -m pip install pillow)") from exc
        except OSError as exc:      # Pillow's "cannot identify image file"
            raise ValueError(f"icon: {icon_path}: {exc}") from exc
        obj["icon"] = AD_ICON_NAME   # the board reads what is packed
    elif "icon" in obj:
        raise ValueError(f"icon: {obj['icon']} is not in {folder}")
    body = json.dumps(obj, separators=(",", ":")).encode("ascii")
    if len(body) > AD_JSON_MAX:
        raise ValueError(f"app.json: {len(body)} bytes once written, "
                         f"longer than {AD_JSON_MAX}")
    return body, icon


def project_name(image: bytes) -> str:
    """Return the project name in the image's app descriptor.

    Raises ValueError when the image carries no descriptor where ESP-IDF
    puts it, right after the image header and the first segment's header.
    """
    end = DESC_OFFSET + DESC_NAME_OFFSET + DESC_NAME_LEN
    if len(image) < end:
        raise ValueError(f"the image is {len(image)} bytes, too short to hold "
                         "an app descriptor")
    (magic,) = struct.unpack_from("<I", image, DESC_OFFSET)
    if magic != DESC_MAGIC:
        raise ValueError(f"the image has no app descriptor (0x{magic:08x} at "
                         f"{DESC_OFFSET}, not 0x{DESC_MAGIC:08x})")
    raw = image[DESC_OFFSET + DESC_NAME_OFFSET:end].split(b"\x00", 1)[0]
    try:
        return raw.decode("ascii")
    except UnicodeDecodeError as exc:
        raise ValueError("the app descriptor's project name is not ASCII") from exc


def is_hidden(name: str) -> bool:
    """Return True for a file or folder name that is never packed.

    A name starting with a dot (`.DS_Store`, `.gitkeep`, `.git`) and what
    Windows and macOS leave in folders (`Thumbs.db`, `desktop.ini`,
    `__MACOSX`, in any case) are hidden; a folder holding only hidden names
    holds nothing to pack.
    """
    return name.startswith(".") or name.casefold() in HIDDEN_NAMES


def _name_refusal(part: str) -> str:
    """Why FAT refuses one part of a name, or "" when it takes it."""
    if not part:
        return "a part of it is empty"
    for ch in part:
        if ch in FL_FAT_REFUSED:
            return f"it holds the character {ch}"
        if ord(ch) < FL_CTRL_END or ord(ch) == FL_DEL:
            return "it holds a control character"
    if part[-1] in ". ":
        return "it ends in a dot or a space"
    return ""


def _collect(folder: str) -> list:
    """Return [(name, path)] for every file `folder` packs, unsorted.

    Hidden files and folders (is_hidden()) are left out; a symlink, a
    folder two levels deep, anything that is not a regular file and a name
    holding a FL_LIST_REFUSED character raise ValueError naming them.
    """
    found = []
    for root, dirs, names in os.walk(folder):
        rel_root = os.path.relpath(root, folder)
        parts = [] if rel_root == os.curdir else rel_root.split(os.sep)
        dirs[:] = [d for d in dirs if not is_hidden(d)]
        for d in dirs:
            rel = "/".join(parts + [d])
            if os.path.islink(os.path.join(root, d)):
                raise ValueError(f"{rel}: a symlink, not a folder")
            if len(parts) + 1 >= FL_MAX_DEPTH:
                raise ValueError(f"{rel}: a folder inside a folder; only files "
                                 "and folders of files are sent, no deeper")
        for n in names:
            if is_hidden(n):
                continue
            rel = "/".join(parts + [n])
            path = os.path.join(root, n)
            if os.path.islink(path):
                raise ValueError(f"{rel}: a symlink, not a file")
            if not os.path.isfile(path):
                raise ValueError(f"{rel}: not an ordinary file")
            for ch in FL_LIST_REFUSED:
                if ch in rel:
                    raise ValueError(f"{rel}: the build cannot carry a name "
                                     f"that holds {ch}: rename it")
            found.append((rel, path))
    return found


def _long_name(rel: str, size: int) -> str:
    """The refusal of a name of `size` bytes, worded true for any letters.

    A plain letter, digit or sign takes one place of the FL_NAME_MAX a name
    has; a letter with an accent or outside the Latin alphabet takes two to
    four, so a count of characters would be false for those names.
    """
    folder = ""
    if "/" in rel:
        folder = " with its folder"
    over = size - FL_NAME_MAX
    if rel.isascii():
        return (f"{rel}: the name is {size} characters{folder}, {over} too "
                f"many: at most {FL_NAME_MAX}")
    return (f"{rel}: the name is too long{folder}: it takes the room of {size} "
            f"plain characters, {over} too many, and at most {FL_NAME_MAX} "
            "fit (a letter with an accent or outside the Latin alphabet "
            "takes the room of two or more)")


def find_folder(path: str) -> str:
    """Return the folder `path` names, its last word matched in any case.

    Returns "" when nothing in the parent folder has that name in any case,
    or there is no parent folder; raises ValueError naming both when two
    entries differ only in case, and naming the parent when it cannot be
    read.
    """
    parent, word = os.path.split(os.path.normpath(path))
    if not parent:
        parent = os.curdir
    try:
        names = sorted(os.listdir(parent))
    except (FileNotFoundError, NotADirectoryError):
        return ""
    except OSError as exc:
        raise ValueError(f"cannot read {parent}: {exc.strerror}") from exc
    found = [n for n in names if n.casefold() == word.casefold()]
    if len(found) > 1:
        raise ValueError(f"{' and '.join(found)} are both here, and the board "
                         "does not tell capital letters apart: keep one of "
                         "them")
    if not found:
        return ""
    return os.path.join(parent, found[0])


def data_folder(path: str, what: str) -> str:
    """Return find_folder(path), refusing a file where the folder should be.

    `what` names the folder the data folder sits in, a sketch's or a
    project's, in the refusal.
    """
    folder = find_folder(path)
    if folder and not os.path.isdir(folder):
        word = os.path.basename(folder)
        raise ValueError(f"a file named {word} is in the {what} folder; "
                         f"{word} must be a folder")
    return folder


def fat_collision(names: list) -> str:
    """Return the first two names FAT takes for one, as "a and b", or "".

    FAT does not tell case apart, so two files whose names differ only in
    case, or a file whose name is a folder's in another case, are one entry
    on the board. `names` are relative, with `/` between the parts.
    """
    seen = {}
    for name in names:
        parts = name.split("/")
        for depth in range(1, len(parts)):
            folder = "/".join(parts[:depth])
            key = folder.casefold()
            other = seen.get(key)
            if other is not None and other[1] == "file":
                return f"{other[0]} and {folder}/"
            if other is None:
                seen[key] = (folder, "folder")
        key = name.casefold()
        other = seen.get(key)
        if other is not None:
            shown = other[0]
            if other[1] == "folder":
                shown += "/"
            return f"{shown} and {name}"
        seen[key] = (name, "file")
    return ""


def files_block(folder: str, dest: int) -> bytes:
    """Return the files block for `folder`, or b"" when it has nothing to pack.

    `dest` is one of DESTS' values. Every limit the board holds the block
    to is checked here, and a refusal is a ValueError naming what is wrong.
    """
    if dest not in DESTS.values():
        raise ValueError(f"dest {dest} is none of {sorted(DESTS.values())}")
    if not os.path.isdir(folder):
        raise ValueError(f"{folder} is not a folder")
    found = _collect(folder)
    if not found:
        return b""
    if len(found) > FL_MAX_FILES:
        raise ValueError(f"{folder} holds {len(found)} files, at most "
                         f"{FL_MAX_FILES} can be sent")
    entries = []
    for rel, path in found:
        for part in rel.split("/"):
            why = _name_refusal(part)
            if why:
                raise ValueError(f"{rel}: the board cannot store a file under "
                                 f"this name: {why}")
        raw = rel.encode("utf-8")
        if len(raw) > FL_NAME_MAX:
            raise ValueError(_long_name(rel, len(raw)))
        entries.append((raw, path))
    # The board moves a file aside to its name plus a suffix while it replaces
    # it, so a name goes before any that extends it, whatever their case.
    entries.sort(key=lambda e: e[0].decode("utf-8").casefold())
    clash = fat_collision(sorted(rel for rel, _ in found))
    if clash:
        raise ValueError(f"{clash}: the board does not tell capital letters "
                         "apart, so these are one name: rename one of them")

    total = FL_HDR_LEN + FL_ENTRY_LEN * len(entries)
    total += sum(os.path.getsize(path) for _, path in entries)
    if total > FL_MAX_BYTES:
        raise ValueError(f"the files in {folder} take {total} bytes, "
                         f"{total - FL_MAX_BYTES} bytes over the "
                         f"{FL_MAX_BYTES} (4 MiB) that can be sent")

    table = b""
    data = b""
    for raw, path in entries:
        try:
            with open(path, "rb") as fh:
                body = fh.read()
        except OSError as exc:
            raise ValueError(f"cannot read {path}: {exc}") from exc
        table += struct.pack(f"<{FL_ENTRY_NAME_LEN}sII", raw, len(body),
                             esp_crc32(body))
        data += body
    if FL_HDR_LEN + len(table) + len(data) != total:
        raise ValueError(f"{folder}: a file changed while it was packed")
    head = struct.pack("<4sBBHII", FL_MAGIC, dest, len(entries), 0, total,
                       esp_crc32(table))
    if len(head) != FL_HDR_LEN:
        raise AssertionError(f"files header is {len(head)} bytes, "
                             f"must be {FL_HDR_LEN}")
    return head + table + data


def build(image: bytes, target: int, name: str, compress: bool,
          appdata: tuple = None, files: bytes = None) -> bytes:
    """Return the container for `image`. Pure, so the test can trust it.

    `appdata` is (json_bytes, icon_bytes_or_empty) and `files` a block from
    files_block(); both need target app. An empty `files` adds nothing.
    """
    if appdata is not None and target != TARGETS["app"]:
        raise ValueError("only an app container carries app data")
    if files and target != TARGETS["app"]:
        raise ValueError("only an app container carries files")
    flags = 0
    block = b""
    if files:
        flags = FLAG_FILES
        block = files
    if appdata is not None:
        flags |= FLAG_APPDATA
        block += appdata_block(*appdata)
    payload = zlib.compress(image, 9) if compress else image
    head = struct.pack(
        "<4sHHBBHII32s",
        MAGIC,
        HDR_VERSION,
        HDR_LEN,
        target,
        1 if compress else 0,
        flags,
        len(payload),
        len(image),
        hashlib.sha256(image).digest(),
    )
    head += struct.pack("<I", esp_crc32(head))
    head += name.encode().ljust(NAME_MAX, b"\x00")
    if len(head) != HDR_LEN:
        raise AssertionError(f"header is {len(head)} bytes, must be {HDR_LEN}")
    return head + block + payload


def refuse(message) -> int:
    """Print one line of refusal on stderr and return the refusal's status."""
    print(str(message).replace("\n", " "), file=sys.stderr)
    return RC_REFUSED


def list_files(a) -> int:
    """Print the files `--files` would pack, one path a line, in UTF-8.

    Prints nothing when the folder is not there or holds only hidden
    files. The bytes go out as UTF-8 whatever the console's encoding, so a
    build system reads back the very paths it hands the packer later.
    """
    if a.files is None:
        return refuse("--list needs --files")
    try:
        folder = data_folder(a.files, a.what)
        found = []
        if folder:
            found = _collect(folder)
    except ValueError as exc:
        return refuse(exc)
    out = "".join(f"{path}\n" for _, path in sorted(found))
    sys.stdout.flush()
    sys.stdout.buffer.write(out.encode("utf-8"))
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--target", required=True, choices=sorted(TARGETS),
                    help="where the board is meant to write this")
    ap.add_argument("--name", default="",
                    help="app name, for --target app only; with --files it "
                         "is the image's project name, the default")
    ap.add_argument("--no-compress", action="store_true",
                    help="store the image as-is instead of deflating it")
    ap.add_argument("--appdata", metavar="DIR",
                    help="pack DIR's app.json and icon into the container "
                         "(--target app only)")
    ap.add_argument("--files", metavar="DIR",
                    help="pack the files of DIR into the container "
                         "(--target app only)")
    ap.add_argument("--dest", default="auto", choices=list(DESTS),
                    help="where the board writes the files: the card, the "
                         "internal memory, or whichever has room (auto)")
    ap.add_argument("--bare-without-files", action="store_true",
                    help="with --files: when DIR is not there or holds "
                         "nothing to pack, write the input image as it is")
    ap.add_argument("--ceiling", metavar="BYTES", type=int,
                    help="refuse an output longer than BYTES")
    ap.add_argument("--what", default="project", choices=WHATS,
                    help="what the app is called in a refusal: an ESP-IDF "
                         "project (the default) or an Arduino sketch")
    ap.add_argument("--list", action="store_true",
                    help="with --files: print the path of every file that "
                         "would be packed, one a line in UTF-8, and write "
                         "nothing")
    ap.add_argument("input", nargs="?", help="the .bin to wrap")
    ap.add_argument("output", nargs="?", help="the .kfw to write")
    a = ap.parse_args()
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(errors="replace")

    if a.list:
        return list_files(a)
    if a.input is None or a.output is None:
        return refuse("an input image and an output file are needed")

    if os.path.realpath(a.output) == os.path.realpath(a.input):
        return refuse(f"{a.output} is the input image, the output must be "
                      "another file")
    try:
        os.remove(a.output)
    except FileNotFoundError:
        pass
    except OSError as exc:
        return refuse(f"cannot remove {a.output}: {exc}")

    if len(a.name) >= NAME_MAX:
        return refuse(f"a name must be under {NAME_MAX} bytes, "
                      f"'{a.name}' is {len(a.name)}")
    if a.name and a.target != "app":
        return refuse("only an app image carries a name")
    if a.appdata is not None and a.target != "app":
        return refuse("only an app container carries --appdata")
    if a.files is not None and a.target != "app":
        return refuse("only an app container carries --files")
    if a.bare_without_files and a.files is None:
        return refuse("--bare-without-files needs --files")
    if a.bare_without_files and a.appdata is not None:
        return refuse("--bare-without-files and --appdata do not go "
                      "together")

    appdata = None
    if a.appdata is not None:
        try:
            appdata = load_appdata(a.appdata)
        except ValueError as exc:
            return refuse(exc)

    try:
        with open(a.input, "rb") as fh:
            image = fh.read()
    except OSError as exc:
        return refuse(f"cannot read {a.input}: {exc}")

    if not image:
        return refuse(f"{a.input} is empty")
    if image[0] != ESP_IMAGE_MAGIC:
        return refuse(f"{a.input} starts with 0x{image[0]:02x}, not the ESP "
                      f"image magic 0x{ESP_IMAGE_MAGIC:02x} - this is not a "
                      "firmware image")

    if a.files is not None and a.name:
        try:
            own = project_name(image)
        except ValueError as exc:
            return refuse(f"{a.input}: {exc}")
        if a.name != own:
            return refuse(f"--name '{a.name}' is not the image's project "
                          f"name '{own}': a package with files keeps the "
                          "project's own name")

    files = b""
    name = a.name
    folder = a.files
    if a.files is not None:
        try:
            folder = data_folder(a.files, a.what)
        except ValueError as exc:
            return refuse(exc)
    if folder or (a.files is not None and not a.bare_without_files):
        try:
            files = files_block(folder or a.files, DESTS[a.dest])
        except ValueError as exc:
            return refuse(exc)
    if files:
        if not name:
            try:
                name = project_name(image)
            except ValueError as exc:
                return refuse(f"{a.input}: {exc}")
        if len(name) > NAME_WITH_FILES_MAX:
            change = (f"rename the sketch to {NAME_WITH_FILES_MAX} characters "
                      "or fewer")
            if a.what == "project":
                change = (f"name the project in {NAME_WITH_FILES_MAX} "
                          "characters or fewer, in project() in "
                          "CMakeLists.txt")
            return refuse(f"the {a.what}'s name '{name}' has {len(name)} "
                          "characters, too many to send a data folder with "
                          f"it: {change}")

    bare = a.bare_without_files and not files
    if bare:
        blob = image
    else:
        try:
            blob = build(image, TARGETS[a.target], name, not a.no_compress,
                         appdata, files)
        except ValueError as exc:
            return refuse(exc)
    if a.ceiling is not None and len(blob) > a.ceiling:
        return refuse(f"the upload would be {len(blob)} bytes, "
                      f"{len(blob) - a.ceiling} bytes over the {a.ceiling} "
                      "that fit: make the data folder or the program smaller")
    try:
        with open(a.output, "wb") as fh:
            fh.write(blob)
    except OSError as exc:
        try:
            os.remove(a.output)
        except OSError:
            pass
        return refuse(f"cannot write {a.output}: {exc}")

    if bare:
        print(f"{a.output}: {len(image)} bytes of image as it is, no files "
              "to pack")
        return 0
    block_len = len(files)
    extra = ""
    if appdata is not None:
        block_len += AD_HDR_LEN + len(appdata[0]) + len(appdata[1])
        extra = (f", app data {len(appdata[0])} bytes of app.json + "
                 f"{len(appdata[1])} bytes of icon")
    if files:
        extra += f", files block {len(files)} bytes"
    ratio = (len(blob) - HDR_LEN - block_len) * 100 // len(image)
    print(f"{a.output}: {len(image)} bytes of image -> {len(blob)} bytes "
          f"({ratio}% of the original, target={a.target}{extra})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
