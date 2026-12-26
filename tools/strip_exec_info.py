#!/usr/bin/env python3
"""Removes the "execution info" header from a .xex that xex-link made.

    strip_exec_info.py <in.xex> <out.xex>

Why: xex-link always writes an execution info header (title id, version).
A title DLL built with Microsoft's tools has none: AuroraFixer.xex, the
sideload DLL PeerPressure itself installs, was the one looked at. With the
header and a title id of 0, PeerPressure did not load this module into a
game whose title id is something else.

What changes in the file, and nothing else:
  - the header's entry leaves the list of optional headers (it is the last
    one, so no other entry moves) and the count goes down by one;
  - its 24 bytes of data become zeros;
  - the header hash in the security info is worked out again;
  - the signature becomes zeros. It was made with a development kit's key,
    which a retail console never accepted, and it no longer matches the
    hash anyway.

The image itself (code and data) is not touched.

The header hash is SHA-1 over bytes [security + 0x17C, image data) followed
by bytes [0, security + 8), as the xex2 library that xex-link uses works it
out. Before changing anything this script works the hash of the input out
the same way and stops if it differs from the one in the file: then the
layout is not what is expected here.
"""

import hashlib
import struct
import sys

EXECUTION_INFO = 0x00040006
INDEX_AT = 0x18
HASH_AT = 0x164          # from the security info: 0x108 + 0x5C
SIGNATURE = (0x08, 0x108)  # from the security info


def header_hash(xex):
    _magic, _flags, data_at, _reserved, security, _count = struct.unpack_from(">4sIIIII", xex, 0)
    return hashlib.sha1(bytes(xex[security + 0x17C:data_at]) + bytes(xex[:security + 8])).digest()


def strip(xex):
    """Returns the changed file and the lines to report."""
    xex = bytearray(xex)
    magic, _flags, data_at, _reserved, security, count = struct.unpack_from(">4sIIIII", xex, 0)
    if magic != b"XEX2":
        raise SystemExit("not a XEX2 file")
    if not (INDEX_AT + count * 8 <= security and security + 0x184 <= data_at <= len(xex)):
        raise SystemExit("the headers are not laid out as expected")
    if header_hash(xex) != bytes(xex[security + HASH_AT:security + HASH_AT + 20]):
        raise SystemExit("the header hash in the file is not the one worked out here; nothing changed")

    entries = [struct.unpack_from(">II", xex, INDEX_AT + index * 8) for index in range(count)]
    keys = [key for key, _value in entries]
    if keys != sorted(keys) or len(set(keys)) != len(keys):
        raise SystemExit("the optional headers are not in ascending order")
    if EXECUTION_INFO not in keys:
        raise SystemExit("there is no execution info header to remove")
    if keys[-1] != EXECUTION_INFO:
        raise SystemExit("the execution info header is not the last one")
    data = entries[-1][1]
    # The key's low byte is the data's length in words: 6, so 24 bytes.
    length = (EXECUTION_INFO & 0xFF) * 4
    index_end = INDEX_AT + count * 8
    if not (index_end <= data and data + length <= security):
        raise SystemExit("the execution info data is not between the header list and the security info")
    for _key, value in entries[:-1]:
        if data <= value < data + length:
            raise SystemExit("another header points into the execution info data")

    report = ["execution info was at %#x: %s" % (data, bytes(xex[data:data + length]).hex())]
    last = INDEX_AT + (count - 1) * 8
    xex[last:last + 8] = bytes(8)
    xex[data:data + length] = bytes(length)
    struct.pack_into(">I", xex, 0x14, count - 1)
    xex[security + SIGNATURE[0]:security + SIGNATURE[1]] = bytes(SIGNATURE[1] - SIGNATURE[0])
    xex[security + HASH_AT:security + HASH_AT + 20] = header_hash(xex)
    report.append("optional headers now: " + ", ".join("%#x" % key for key in keys[:-1]))
    report.append("header hash now: " + bytes(xex[security + HASH_AT:security + HASH_AT + 20]).hex())
    return bytes(xex), report


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    with open(sys.argv[1], "rb") as handle:
        before = handle.read()
    after, report = strip(before)
    _magic, _flags, data_at, _reserved, security, _count = struct.unpack_from(">4sIIIII", after, 0)
    if len(after) != len(before) or after[data_at:] != before[data_at:]:
        raise SystemExit("the image changed; nothing written")
    changed = [at for at in range(data_at) if after[at] != before[at]]
    allowed = set(range(0x14, 0x18)) | set(range(INDEX_AT, security)) | set(range(security + 8, security + 0x108)) \
        | set(range(security + HASH_AT, security + HASH_AT + 20))
    if not set(changed) <= allowed:
        raise SystemExit("bytes changed outside the header list, the signature and the hash; nothing written")
    with open(sys.argv[2], "wb") as handle:
        handle.write(after)
    for line in report:
        print(line)
    print("%d header bytes changed, image unchanged, %d bytes written" % (len(changed), len(after)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
