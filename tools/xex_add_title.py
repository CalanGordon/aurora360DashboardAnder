#!/usr/bin/env python3
"""Gives a .xex that has no title id one, by adding an "execution info" header.

    xex_add_title.py <in.xex> <out.xex> <title id, 8 hex digits>
    xex_add_title.py --self-test [<a real .xex without execution info> ...]

Why: PeerPressure matches a side-load DLL to a program by the program's
title id. Aurora.xex carries no execution info header, so it has no title
id to match. This writes a COPY of such a file with the header added; the
input file is never changed.

What changes in the copy, and nothing else:
  - one entry joins the list of optional headers, in its place by key, so
    the entries after it move down by 8 bytes into bytes that were zero,
    and the count goes up by one;
  - 24 bytes that were zero, in the unused space after the security info,
    become the execution info: media id 0, version 0, base version 0, the
    title id, platform 0, executable table 0, disc 1 of 1, save game id 0
    (the same shape as a home-made program this console already runs);
  - the header hash in the security info is worked out again.

The image (code and data), every other header, and the signature are not
touched. The signature no longer matches the hash; a console that checks
signatures would refuse the file.

The header hash is SHA-1 over bytes [security + 0x17C, image data) followed
by bytes [0, security + 8). Before changing anything this script works the
hash of the input out the same way and stops if it differs from the one in
the file: then the layout is not what is expected here.
"""

import hashlib
import struct
import sys

EXECUTION_INFO = 0x00040006
INDEX_AT = 0x18
HASH_AT = 0x164          # from the security info
SECURITY_FIXED = 0x184   # the security info before its page list
PAGE_ENTRY = 24


class Refused(Exception):
    """The file is not laid out the way this script needs; nothing is written."""


def fields(xex):
    magic, flags, data_at, reserved, security, count = struct.unpack_from(">4sIIIII", xex, 0)
    return magic, flags, data_at, reserved, security, count


def header_hash(xex):
    _magic, _flags, data_at, _reserved, security, _count = fields(xex)
    return hashlib.sha1(bytes(xex[security + 0x17C:data_at]) + bytes(xex[:security + 8])).digest()


def entries_of(xex):
    count = fields(xex)[5]
    return [struct.unpack_from(">II", xex, INDEX_AT + index * 8) for index in range(count)]


def data_range(xex, key, value):
    """Where an optional header's data sits, or None when the value is the data."""
    low = key & 0xFF
    if low in (0, 1):
        return None
    if low == 0xFF:
        if value + 4 > len(xex):
            raise Refused("header %#x points outside the file" % key)
        return value, value + struct.unpack_from(">I", xex, value)[0]
    return value, value + low * 4


def used_ranges(xex):
    """Every stretch of the headers that something is known to use."""
    _magic, _flags, data_at, _reserved, security, count = fields(xex)
    pages = struct.unpack_from(">I", xex, security + 0x180)[0]
    used = [(0, INDEX_AT + count * 8), (security, security + SECURITY_FIXED + pages * PAGE_ENTRY)]
    for key, value in entries_of(xex):
        span = data_range(xex, key, value)
        if span is not None:
            if not (0 < span[0] <= span[1] <= data_at):
                raise Refused("header %#x has its data outside the headers" % key)
            used.append(span)
    return sorted(used)


def execution_info(title_id):
    return struct.pack(">IIIIBBBBI", 0, 0, 0, title_id, 0, 0, 1, 1, 0)


def add_title(xex, title_id):
    """Returns the changed copy and the lines to report."""
    xex = bytearray(xex)
    magic, _flags, data_at, _reserved, security, count = fields(xex)
    if magic != b"XEX2":
        raise Refused("not a XEX2 file")
    if not 0 < title_id <= 0xFFFFFFFF:
        raise Refused("the title id must be between 1 and FFFFFFFF")
    index_end = INDEX_AT + count * 8
    if not (index_end <= security and security + SECURITY_FIXED <= data_at <= len(xex)):
        raise Refused("the headers are not laid out as expected")
    if header_hash(xex) != bytes(xex[security + HASH_AT:security + HASH_AT + 20]):
        raise Refused("the header hash in the file is not the one worked out here")

    entries = entries_of(xex)
    keys = [key for key, _value in entries]
    if keys != sorted(keys) or len(set(keys)) != len(keys):
        raise Refused("the optional headers are not in ascending order")
    if EXECUTION_INFO in keys:
        raise Refused("the file already has an execution info header")

    used = used_ranges(xex)
    for (_a, end), (start, _b) in zip(used, used[1:]):
        if start < end:
            raise Refused("two parts of the headers overlap")

    # Room for one more entry: the 8 bytes after the list must be unused zeros.
    after_index = min(start for start, _end in used if start >= index_end)
    if after_index - index_end < 8 or any(xex[index_end:index_end + 8]):
        raise Refused("no free space after the list of optional headers")

    # Room for the data: the first run of unused zeros after the security
    # info, at a multiple of 4, with 4 spare zero bytes before and after.
    length = (EXECUTION_INFO & 0xFF) * 4
    security_end = [end for start, end in used if start == security][0]
    place = None
    edges = [end for _start, end in used if end >= security_end] + [data_at]
    starts = [start for start, _end in used if start >= security_end] + [data_at]
    for gap_start in sorted(set(edges)):
        gap_end = min([start for start in starts if start >= gap_start] or [data_at])
        at = (gap_start + 4 + 3) & ~3
        if at + length + 4 <= gap_end and not any(xex[gap_start:gap_end]):
            place = at
            break
    if place is None:
        raise Refused("no free space in the headers for the execution info")

    position = len([key for key in keys if key < EXECUTION_INFO])
    entries.insert(position, (EXECUTION_INFO, place))
    for index, (key, value) in enumerate(entries):
        struct.pack_into(">II", xex, INDEX_AT + index * 8, key, value)
    struct.pack_into(">I", xex, 0x14, count + 1)
    xex[place:place + length] = execution_info(title_id)
    xex[security + HASH_AT:security + HASH_AT + 20] = header_hash(xex)

    report = [
        "title id %08X; execution info put at %#x: %s" % (title_id, place, bytes(xex[place:place + length]).hex()),
        "optional headers now: " + ", ".join("%#x" % key for key, _value in entries),
        "header hash now: " + bytes(xex[security + HASH_AT:security + HASH_AT + 20]).hex(),
    ]
    return bytes(xex), report


def verify(before, after, title_id):
    """Checks the result against the input in a way that does not reuse add_title's sums.

    Returns the number of header bytes that differ; raises Refused on anything unexpected.
    """
    if len(after) != len(before):
        raise Refused("the file's length changed")
    magic, flags, data_at, reserved, security, count = fields(before)
    if fields(after) != (magic, flags, data_at, reserved, security, count + 1):
        raise Refused("the fixed part of the header changed in an unexpected way")
    if after[data_at:] != before[data_at:]:
        raise Refused("the image changed")

    old = dict(entries_of(before))
    new = entries_of(after)
    new_keys = [key for key, _value in new]
    if new_keys != sorted(set(old) | {EXECUTION_INFO}):
        raise Refused("the list of optional headers is not the old one plus execution info, in order")
    place = None
    for key, value in new:
        if key == EXECUTION_INFO:
            place = value
            continue
        if value != old[key]:
            raise Refused("header %#x no longer points where it did" % key)
        span = data_range(before, key, value)
        if span is not None and after[span[0]:span[1]] != before[span[0]:span[1]]:
            raise Refused("the data of header %#x changed" % key)
    media, version, base, title, platform, table, disc, discs, save = struct.unpack_from(">IIIIBBBBI", after, place)
    if (media, version, base, title, platform, table, disc, discs, save) != (0, 0, 0, title_id, 0, 0, 1, 1, 0):
        raise Refused("the execution info does not read back as written")

    old_end = INDEX_AT + count * 8
    allowed = set(range(0x14, 0x18)) | set(range(INDEX_AT, old_end + 8)) | set(range(place, place + 24)) \
        | set(range(security + HASH_AT, security + HASH_AT + 20))
    changed = [at for at in range(data_at) if after[at] != before[at]]
    if not set(changed) <= allowed:
        raise Refused("bytes changed outside the header list, the new data and the hash")
    for at in list(range(old_end, old_end + 8)) + list(range(place - 4, place + 28)):
        if before[at] != 0:
            raise Refused("a byte that was written over, or beside the new data, was not zero before")
    if header_hash(after) != after[security + HASH_AT:security + HASH_AT + 20]:
        raise Refused("the header hash in the result is not right")
    if after[security + 8:security + HASH_AT] != before[security + 8:security + HASH_AT]:
        raise Refused("the signature or the image details changed")
    return len(changed)


def synthetic(with_gap=True, sorted_keys=True, pages=3):
    """A small made-up XEX2 header laid out like Aurora's, with a right hash."""
    data_at = 0x1000
    security = 0xF8 if with_gap else INDEX_AT + 5 * 8
    security_end = security + SECURITY_FIXED + pages * PAGE_ENTRY
    name = security_end
    unknown = name + 0x10
    imports = 0xE00
    keys = [(0x00010100, 0x82001000), (0x00010201, 0x82000000), (0x000103FF, imports),
            (0x000183FF, name), (0x00040404, unknown)]
    if not sorted_keys:
        keys[0], keys[1] = keys[1], keys[0]
    xex = bytearray(data_at + 0x200)
    struct.pack_into(">4sIIIII", xex, 0, b"XEX2", 1, data_at, 0, security, len(keys))
    for index, (key, value) in enumerate(keys):
        struct.pack_into(">II", xex, INDEX_AT + index * 8, key, value)
    struct.pack_into(">II", xex, security, SECURITY_FIXED + pages * PAGE_ENTRY, 0x10000)
    for at in range(security + 8, security_end):
        xex[at] = (at * 7 + 1) & 0xFF or 1
    struct.pack_into(">I", xex, security + 0x180, pages)
    struct.pack_into(">I", xex, name, 0x10)
    xex[name + 4:name + 14] = b"Sample.exe"
    xex[unknown:unknown + 0x10] = bytes(range(1, 17))
    struct.pack_into(">I", xex, imports, 0x200)
    for at in range(imports + 4, imports + 0x200):
        xex[at] = (at * 3 + 5) & 0xFF or 1
    for at in range(data_at, len(xex)):
        xex[at] = (at * 11 + 3) & 0xFF
    xex[security + HASH_AT:security + HASH_AT + 20] = header_hash(xex)
    return bytes(xex)


def self_test(real_files):
    checks = 0

    def expect(condition, what):
        nonlocal checks
        checks += 1
        if not condition:
            raise SystemExit("SELF-TEST FAILED: " + what)

    def refused(xex, title_id, what):
        try:
            add_title(xex, title_id)
        except Refused:
            expect(True, what)
        else:
            expect(False, what + " was not refused")

    base = synthetic()
    after, _report = add_title(base, 0x4E534155)
    expect(verify(base, after, 0x4E534155) > 0, "made-up file: result verified")
    keys = [key for key, _value in entries_of(after)]
    expect(keys == [0x10100, 0x10201, 0x103FF, 0x183FF, 0x40006, 0x40404], "new entry sits in order")
    place = dict(entries_of(after))[EXECUTION_INFO]
    expect(after[place:place + 24].hex() == "0000000000000000000000004e5341550000010100000000", "data bytes")
    expect(place % 4 == 0, "data at a multiple of 4")

    refused(after, 0x4E534155, "a file that already has execution info")
    refused(base, 0, "title id 0")
    refused(b"XEX1" + base[4:], 1, "wrong magic")
    refused(synthetic(with_gap=False), 1, "no room after the header list")
    refused(synthetic(sorted_keys=False), 1, "headers out of order")
    damaged = bytearray(base)
    damaged[0x1F] ^= 1
    refused(bytes(damaged), 1, "a file whose hash does not match")
    full = bytearray(base)
    _m, _f, data_at, _r, security, _c = fields(full)
    for start, end in zip([e for _s, e in used_ranges(full)], [s for s, _e in used_ranges(full)][1:] + [data_at]):
        if start >= security:
            for at in range(start, end):
                full[at] = 0xAA
    full[security + HASH_AT:security + HASH_AT + 20] = header_hash(full)
    refused(bytes(full), 1, "no zero space for the data")

    # verify() must catch each kind of wrong result.
    for what, change in (("image byte", lambda x: x.__setitem__(0x1100, x[0x1100] ^ 1)),
                         ("other header's data", lambda x: x.__setitem__(0xE10, x[0xE10] ^ 1)),
                         ("signature byte", lambda x: x.__setitem__(0xF8 + 0x20, x[0xF8 + 0x20] ^ 1)),
                         ("hash byte", lambda x: x.__setitem__(0xF8 + HASH_AT, x[0xF8 + HASH_AT] ^ 1)),
                         ("title id", lambda x: x.__setitem__(place + 15, x[place + 15] ^ 1)),
                         ("count", lambda x: x.__setitem__(0x17, x[0x17] + 1))):
        wrong = bytearray(after)
        change(wrong)
        try:
            verify(base, bytes(wrong), 0x4E534155)
        except Refused:
            expect(True, what)
        else:
            expect(False, "verify() missed a changed " + what)

    for title_id in (1, 0x57473336, 0xFFFFFFFF):
        for pages in (1, 6, 40):
            sample = synthetic(pages=pages)
            result, _report = add_title(sample, title_id)
            expect(verify(sample, result, title_id) > 0, "made-up file, %d pages, %08X" % (pages, title_id))

    for path in real_files:
        with open(path, "rb") as handle:
            real = handle.read()
        result, _report = add_title(real, 0x4E534155)
        changed = verify(real, result, 0x4E534155)
        expect(changed > 0, path)
        print("real file %s: %d header bytes differ, image unchanged" % (path.replace("\\", "/").split("/")[-1], changed))
    print("xex_add_title self-test: %d checks passed" % checks)
    return 0


def main():
    if len(sys.argv) >= 2 and sys.argv[1] == "--self-test":
        return self_test(sys.argv[2:])
    if len(sys.argv) != 4:
        raise SystemExit(__doc__)
    try:
        title_id = int(sys.argv[3], 16)
    except ValueError:
        raise SystemExit("the title id must be hex digits, for example 4E534155")
    with open(sys.argv[1], "rb") as handle:
        before = handle.read()
    try:
        after, report = add_title(before, title_id)
        changed = verify(before, after, title_id)
    except Refused as problem:
        raise SystemExit("%s; nothing written" % problem)
    with open(sys.argv[2], "wb") as handle:
        handle.write(after)
    for line in report:
        print(line)
    print("%d header bytes differ, image unchanged, %d bytes written" % (changed, len(after)))
    print("SHA-256 in:  " + hashlib.sha256(before).hexdigest())
    print("SHA-256 out: " + hashlib.sha256(after).hexdigest())
    return 0


if __name__ == "__main__":
    sys.exit(main())
