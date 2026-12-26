#!/usr/bin/env python3
"""Checks the finished NightsilkStats.xex.

    check_xex.py <file.xex> <file.elf> <imports.txt> <load address> <stage>

imports.txt is the output of `xex-link imports <file.xex>`.

Checks: it is a XEX2 and a title DLL (the TITLE and DLL flags and no
others), with 64 KB pages, at the load address asked for, inside the range
where games and their DLLs load; it may be used from any media and in any
region; it has no execution info header and no thread-local storage
header; its header hash is right for the headers as they are; its entry point is the linked image's; the image inside is a
PowerPC PE whose code and data are byte for byte the linked image's (the
import stubs aside, which xex-link rewrites); and it imports exactly the
functions its stage needs and nothing else.
"""

import hashlib
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "emu"))
from run_emu import Elf  # noqa: E402

MODULE_FLAGS = {0x01: "TITLE", 0x02: "EXPORTS_TO_TITLE", 0x04: "SYSTEM_DEBUGGER", 0x08: "DLL",
                0x10: "MODULE_PATCH", 0x20: "PATCH_FULL", 0x40: "PATCH_DELTA", 0x80: "USER_MODE"}
IMAGE_FLAG_SMALL_PAGES = 0x10000000

# Where the console loads images with 64 KB pages that are not encrypted:
# the kernel and system files at the bottom, games from 0x82000000.
TITLE_RANGE = (0x82000000, 0x8C000000)
LARGE_PAGE = 0x10000

# Stage 1: a thread, a wait, the clock, files, and the running program's name.
STAGE1_IMPORTS = """
xboxkrnl.exe 0x000d function
xboxkrnl.exe 0x005a function
xboxkrnl.exe 0x0084 function
xboxkrnl.exe 0x00cf function
xboxkrnl.exe 0x00d2 function
xboxkrnl.exe 0x00db function
xboxkrnl.exe 0x00e7 function
xboxkrnl.exe 0x00f0 function
xboxkrnl.exe 0x00ff function
xboxkrnl.exe 0x01af variable
""".split()
# Stage 2 adds the title id, temperatures, memory and network counters.
STAGE2_IMPORTS = STAGE1_IMPORTS + """
xam.xex 0x01cf function
xboxkrnl.exe 0x0029 function
xboxkrnl.exe 0x00c6 function
xboxkrnl.exe 0x0209 function
""".split()


def lines_of(words):
    return sorted(" ".join(words[at:at + 3]) for at in range(0, len(words), 3))


def main():
    if len(sys.argv) != 6 or sys.argv[5] not in ("1", "2"):
        raise SystemExit(__doc__)
    xex_path, elf_path, imports_path, wanted_base, stage = sys.argv[1:]
    wanted_base = int(wanted_base, 0)
    expected = lines_of(STAGE1_IMPORTS if stage == "1" else STAGE2_IMPORTS)
    with open(xex_path, "rb") as handle:
        xex = handle.read()
    elf = Elf(elf_path)
    problems = []

    def check(condition, what):
        if not condition:
            problems.append(what)

    magic, module_flags, headers_size, _discardable, security, count = struct.unpack_from(">4sIIIII", xex, 0)
    check(magic == b"XEX2", "not a XEX2 file: %r" % magic)
    names = [name for bit, name in MODULE_FLAGS.items() if module_flags & bit]
    print("file size        %d bytes" % len(xex))
    print("module flags     %#010x (%s)" % (module_flags, ", ".join(names) or "none"))
    check(module_flags == 0x09, "module flags are %#x, expected 0x9 (TITLE and DLL: a title DLL)" % module_flags)

    optional = {}
    keys = []
    for index in range(count):
        key, value = struct.unpack_from(">II", xex, 0x18 + index * 8)
        optional[key] = value
        keys.append(key)
    print("optional headers " + ", ".join("%#x" % key for key in keys))
    check(keys == sorted(set(keys)), "the optional headers are not in ascending order, which the console's search needs")

    # SHA-1 over [security + 0x17C, image data) then [0, security + 8), as the xex2 library works it out.
    worked_out = hashlib.sha1(xex[security + 0x17C:headers_size] + xex[:security + 8]).digest()
    stored = xex[security + 0x164:security + 0x178]
    print("header hash      %s (%s)" % (stored.hex(), "right" if stored == worked_out else "WRONG"))
    check(stored == worked_out, "the header hash does not belong to these headers")
    print("signature        %s" % ("zeros (unsigned)" if not any(xex[security + 8:security + 0x108]) else "present"))

    _info_size, image_size = struct.unpack_from(">II", xex, security)
    image_flags, load_address = struct.unpack_from(">II", xex, security + 0x10C)
    regions, media = struct.unpack_from(">II", xex, security + 0x178)
    print("image size       %#x (%d KB of the game's memory)" % (image_size, image_size // 1024))
    print("image flags      %#010x (%s pages)" % (image_flags, "4 KB" if image_flags & IMAGE_FLAG_SMALL_PAGES else "64 KB"))
    print("load address     %#010x" % load_address)
    print("regions, media   %#010x, %#010x (all ones: any region, any media)" % (regions, media))
    check(load_address == wanted_base, "load address is %#x, expected %#x" % (load_address, wanted_base))
    check(load_address != 0x9B000000, "load address is ToyPortal360's")
    check(TITLE_RANGE[0] + 0x04000000 <= load_address and load_address + image_size <= TITLE_RANGE[1],
          "the image is not well above where games load, inside %#x-%#x" % (TITLE_RANGE[0], TITLE_RANGE[1] - 1))
    check(not image_flags & IMAGE_FLAG_SMALL_PAGES, "the 4 KB pages flag is set; this range takes 64 KB pages")
    check(load_address % LARGE_PAGE == 0, "the load address is not on a 64 KB page")
    check(image_size % LARGE_PAGE == 0 and 0 < image_size <= 0x60000, "odd image size %#x" % image_size)
    check(regions == 0xFFFFFFFF and media == 0xFFFFFFFF, "the file is limited to some regions or media")

    entry = optional.get(0x00010100)
    base_header = optional.get(0x00010201)
    print("entry point      %s" % ("%#010x" % entry if entry is not None else "missing"))
    print("image base       %s" % ("%#010x" % base_header if base_header is not None else "not given"))
    check(entry == elf.entry, "entry point differs from the linked image's %#x" % elf.entry)
    check(entry is not None and load_address + LARGE_PAGE <= entry < load_address + image_size,
          "entry point is outside the image")
    check(base_header in (None, wanted_base), "image base header is %r" % base_header)
    if 0x000080FF in optional:
        print("note: the file has a bounding path header")
    check(0x00020104 not in optional, "the file has a thread-local storage header")
    check(0x00040006 not in optional,
          "the file has an execution info header; a title DLL has none (tools/strip_exec_info.py removes it)")
    check(set(optional) == {0x000003FF, 0x00010100, 0x00010201, 0x000103FF},
          "the optional headers are not exactly: file format, entry point, image base, imports")

    # The image inside: only the plain, unencrypted form is understood here.
    image = None
    format_at = optional.get(0x000003FF)
    if format_at is None:
        check(False, "no file format header")
    else:
        size, encryption, compression = struct.unpack_from(">IHH", xex, format_at)
        print("encryption %d, compression %d (0 and 1 mean none and plain blocks)" % (encryption, compression))
        check(encryption == 0, "the image is encrypted, so it cannot be compared here")
        check(compression == 1, "the image is compressed, so it cannot be compared here")
        if encryption == 0 and compression == 1:
            image = bytearray()
            position = headers_size
            for at in range(format_at + 8, format_at + size, 8):
                data_size, zero_size = struct.unpack_from(">II", xex, at)
                image += xex[position:position + data_size] + bytes(zero_size)
                position += data_size
            check(position == len(xex), "the file has %d bytes after its image" % (len(xex) - position))
            check(len(image) == image_size, "image is %#x bytes, header says %#x" % (len(image), image_size))

    if image is not None:
        check(image[:2] == b"MZ", "the image does not start with a PE header")
        (pe_at,) = struct.unpack_from("<I", image, 0x3C)
        check(image[pe_at:pe_at + 4] == b"PE\0\0", "no PE signature")
        (machine,) = struct.unpack_from("<H", image, pe_at + 4)
        print("PE machine       %#06x (0x01f2 is big-endian PowerPC)" % machine)
        check(machine == 0x01F2, "PE machine is %#x" % machine)
        for section in elf.loaded():
            if section["type"] == 8:
                continue
            start = section["addr"] - load_address
            ours = elf.bytes_of(section)
            theirs = bytes(image[start:start + len(ours)])
            same = ours == theirs
            rewritten = section["name"] in (".xthunks", ".xvars")
            print("section %-10s %#010x %6d bytes  %s" % (
                section["name"], section["addr"], len(ours),
                "identical" if same else "rewritten by xex-link" if rewritten else "DIFFERENT"))
            check(same or rewritten, "section %s differs between the linked image and the XEX" % section["name"])

    with open(imports_path) as handle:
        listed = sorted(line.strip() for line in handle if line.strip())
    print("imports (%d):" % len(listed))
    for line in listed:
        print("    " + line)
    check(listed == expected, "imports differ: unexpected %r, missing %r" % (
        sorted(set(listed) - set(expected)), sorted(set(expected) - set(listed))))

    for problem in problems:
        print("FAIL  " + problem)
    print("xex check: %s" % ("FAILED, %d problems" % len(problems) if problems else "passed"))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
