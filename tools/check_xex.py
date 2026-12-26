#!/usr/bin/env python3
"""Checks the finished NightsilkStats.xex.

    check_xex.py <file.xex> <file.elf> <imports.txt> <load address>

imports.txt is the output of `xex-link imports <file.xex>`.

Checks: it is a XEX2, a DLL and not a title, with 4 KB pages, at the load
address asked for; its entry point is the linked image's; the image inside
is a PowerPC PE whose code and data are byte for byte the linked image's
(the import stubs aside, which xex-link rewrites); and it imports exactly
the functions the plugin needs and nothing else.
"""

import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "emu"))
from run_emu import Elf  # noqa: E402

MODULE_FLAGS = {0x01: "TITLE", 0x02: "EXPORTS_TO_TITLE", 0x04: "SYSTEM_DEBUGGER", 0x08: "DLL",
                0x10: "MODULE_PATCH", 0x20: "PATCH_FULL", 0x40: "PATCH_DELTA", 0x80: "USER_MODE"}
IMAGE_FLAG_SMALL_PAGES = 0x10000000

EXPECTED_IMPORTS = """
xam.xex 0x01cf function
xboxkrnl.exe 0x000d function
xboxkrnl.exe 0x0029 function
xboxkrnl.exe 0x005a function
xboxkrnl.exe 0x0084 function
xboxkrnl.exe 0x00c6 function
xboxkrnl.exe 0x00cf function
xboxkrnl.exe 0x00d2 function
xboxkrnl.exe 0x00db function
xboxkrnl.exe 0x00e7 function
xboxkrnl.exe 0x00f0 function
xboxkrnl.exe 0x00ff function
xboxkrnl.exe 0x01af variable
xboxkrnl.exe 0x0209 function
""".split("\n")


def main():
    if len(sys.argv) != 5:
        raise SystemExit(__doc__)
    xex_path, elf_path, imports_path, wanted_base = sys.argv[1:]
    wanted_base = int(wanted_base, 0)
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
    check(module_flags == 0x08, "module flags are %#x, expected 0x8 (a DLL and nothing else)" % module_flags)

    optional = {}
    for index in range(count):
        key, value = struct.unpack_from(">II", xex, 0x18 + index * 8)
        optional[key] = value
    print("optional headers " + ", ".join("%#x" % key for key in sorted(optional)))

    _info_size, image_size = struct.unpack_from(">II", xex, security)
    image_flags, load_address = struct.unpack_from(">II", xex, security + 0x10C)
    print("image size       %#x" % image_size)
    print("image flags      %#010x%s" % (image_flags, " (4 KB pages)" if image_flags & IMAGE_FLAG_SMALL_PAGES else ""))
    print("load address     %#010x" % load_address)
    check(load_address == wanted_base, "load address is %#x, expected %#x" % (load_address, wanted_base))
    check(load_address != 0x9B000000, "load address is ToyPortal360's")
    check(0x90000000 <= load_address and load_address + image_size <= 0xA0000000,
          "the image is not inside the system modules' range 0x90000000-0x9FFFFFFF")
    check(image_flags & IMAGE_FLAG_SMALL_PAGES, "the 4 KB pages flag is not set")
    check(image_size % 0x1000 == 0 and 0 < image_size <= 0x40000, "odd image size %#x" % image_size)

    entry = optional.get(0x00010100)
    base_header = optional.get(0x00010201)
    print("entry point      %s" % ("%#010x" % entry if entry is not None else "missing"))
    print("image base       %s" % ("%#010x" % base_header if base_header is not None else "not given"))
    check(entry == elf.entry, "entry point differs from the linked image's %#x" % elf.entry)
    check(entry is not None and load_address + 0x1000 <= entry < load_address + image_size,
          "entry point is outside the image")
    check(base_header in (None, wanted_base), "image base header is %r" % base_header)
    for key, name in ((0x000080FF, "a bounding path"), (0x00020104, "TLS"), (0x00040006, "execution info")):
        if key in optional:
            print("note: the file has %s header" % name)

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
    expected = sorted(line for line in EXPECTED_IMPORTS if line)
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
