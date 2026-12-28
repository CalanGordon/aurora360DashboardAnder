#!/usr/bin/env python3
"""Writes a copy of a development-kit .xex with its signature and encryption removed.

    xex_unprotect.py <in.xex> <out.xex>
    xex_unprotect.py --self-test

Why: a program built with Microsoft's development kit (Aurora.xex is one) is
signed, and its code is encrypted with a key that is itself locked with the
development kit's key, which is sixteen zero bytes. Home-made programs that
this console runs (the recorder, WeatherGuru 360) are neither signed nor
encrypted. When one byte of a signed file's header changes, its signature
stops matching; this console then refused the file. This writes a COPY that
has the same shape as the home-made programs, so that its header can be
changed. The input file is never changed.

What is different in the copy, and nothing else:
  - the program data after the headers is the decrypted form of the same
    bytes (same length, same place);
  - the "encryption" field of the file format header goes from 1 to 0;
  - the locked data key (16 bytes) and the signature (256 bytes) in the
    security info become zeros;
  - the header hash in the security info is worked out again.

Proof that the decrypted data is right: the security info holds a chain of
SHA-1 values, one per page of the loaded program, made from the decrypted
bytes. This script rebuilds the loaded program from the decrypted data and
checks every one of them, before and after writing. A wrong key cannot pass.

Only the layout Aurora.xex has is handled: encryption 1 ("normal"),
compression 1 ("basic": plain blocks, each followed by a run of zeros that
is not stored). Anything else is refused. AES is done by the openssl
command, which macOS and Ubuntu both have.
"""

import hashlib
import struct
import subprocess
import sys

INDEX_AT = 0x18
FILE_FORMAT = 0x000003FF
SIGNATURE = (0x08, 0x108)   # from the security info
SECTION_HASH = 0x114
FILE_KEY = (0x150, 0x160)
HASH_AT = 0x164
PAGES_AT = 0x180
DEVELOPMENT_KEY = bytes(16)


class Refused(Exception):
    """The file is not what this script handles; nothing is written."""


def aes(mode, key, data, decrypt=True, iv=None):
    command = ["openssl", "enc", "-aes-128-" + mode, "-d" if decrypt else "-e", "-K", key.hex(), "-nopad"]
    if iv is not None:
        command += ["-iv", iv.hex()]
    done = subprocess.run(command, input=bytes(data), capture_output=True)
    if done.returncode != 0 or len(done.stdout) != len(data):
        raise Refused("openssl could not do the AES step: " + done.stderr.decode("latin-1").strip())
    return done.stdout


def fields(xex):
    return struct.unpack_from(">4sIIIII", xex, 0)


def header_hash(xex):
    _magic, _flags, data_at, _reserved, security, _count = fields(xex)
    return hashlib.sha1(bytes(xex[security + 0x17C:data_at]) + bytes(xex[:security + 8])).digest()


def layout(xex):
    """Checks the headers and returns what is needed to read the program data."""
    magic, _flags, data_at, _reserved, security, count = fields(xex)
    if magic != b"XEX2":
        raise Refused("not a XEX2 file")
    if not (INDEX_AT + count * 8 <= security and security + PAGES_AT + 4 <= data_at <= len(xex)):
        raise Refused("the headers are not laid out as expected")
    if header_hash(xex) != bytes(xex[security + HASH_AT:security + HASH_AT + 20]):
        raise Refused("the header hash in the file is not the one worked out here")
    entries = dict(struct.unpack_from(">II", xex, INDEX_AT + index * 8) for index in range(count))
    if FILE_FORMAT not in entries:
        raise Refused("there is no file format header")
    at = entries[FILE_FORMAT]
    size, encryption, compression = struct.unpack_from(">IHH", xex, at)
    if compression != 1 or size < 16 or (size - 8) % 8:
        raise Refused("the program data is not stored as plain blocks (compression %d)" % compression)
    blocks = [struct.unpack_from(">II", xex, at + 8 + index * 8) for index in range((size - 8) // 8)]
    stored = sum(data for data, _zeros in blocks)
    image_size, = struct.unpack_from(">I", xex, security + 4)
    image_flags, = struct.unpack_from(">I", xex, security + 0x10C)
    pages, = struct.unpack_from(">I", xex, security + PAGES_AT)
    if stored != len(xex) - data_at or stored % 16:
        raise Refused("the stored program data is not the length the headers give")
    if sum(data + zeros for data, zeros in blocks) > image_size:
        raise Refused("the blocks are longer than the loaded program")
    if security + PAGES_AT + 4 + pages * 24 > data_at or pages == 0:
        raise Refused("the list of pages does not fit in the headers")
    return {"data_at": data_at, "security": security, "format_at": at, "encryption": encryption,
            "blocks": blocks, "image_size": image_size, "pages": pages,
            "page": 0x1000 if image_flags & 0x10000000 else 0x10000}


def loaded_image(stream, shape):
    """The program as it sits in memory: each block, then its run of zeros."""
    out = bytearray()
    at = 0
    for data, zeros in shape["blocks"]:
        out += stream[at:at + data]
        out += bytes(zeros)
        at += data
    out += bytes(shape["image_size"] - len(out))
    return bytes(out)


def pages_match(xex, stream, shape):
    """True when every page hash in the security info fits this program data."""
    security = shape["security"]
    table = security + PAGES_AT + 4
    entries = [bytes(xex[table + index * 24:table + index * 24 + 24]) for index in range(shape["pages"])]
    image = loaded_image(stream, shape)
    starts = []
    at = 0
    for entry in entries:
        starts.append(at)
        at += (struct.unpack(">I", entry[:4])[0] >> 4) * shape["page"]
    if at != shape["image_size"]:
        return False
    starts.append(at)
    # The first page and its entry are covered by the section hash; each
    # entry holds the hash of the next page and that page's entry.
    expected = bytes(xex[security + SECTION_HASH:security + SECTION_HASH + 20])
    for index, entry in enumerate(entries):
        if hashlib.sha1(image[starts[index]:starts[index + 1]] + entry).digest() != expected:
            return False
        expected = entry[4:]
    return expected == bytes(20)


def unprotect(xex):
    """Returns the changed copy and the lines to report."""
    xex = bytearray(xex)
    shape = layout(xex)
    if shape["encryption"] != 1:
        raise Refused("the file is not encrypted (encryption %d)" % shape["encryption"])
    security, data_at = shape["security"], shape["data_at"]
    locked_key = bytes(xex[security + FILE_KEY[0]:security + FILE_KEY[1]])
    data_key = aes("ecb", DEVELOPMENT_KEY, locked_key)
    plain = aes("cbc", data_key, xex[data_at:], iv=bytes(16))
    if not pages_match(xex, plain, shape):
        raise Refused("the program data does not open with the development kit's key")

    xex[data_at:] = plain
    struct.pack_into(">H", xex, shape["format_at"] + 4, 0)
    xex[security + FILE_KEY[0]:security + FILE_KEY[1]] = bytes(16)
    xex[security + SIGNATURE[0]:security + SIGNATURE[1]] = bytes(SIGNATURE[1] - SIGNATURE[0])
    xex[security + HASH_AT:security + HASH_AT + 20] = header_hash(xex)
    report = [
        "%d bytes of program data decrypted; all %d page hashes fit" % (len(plain), shape["pages"]),
        "header hash now: " + bytes(xex[security + HASH_AT:security + HASH_AT + 20]).hex(),
    ]
    return bytes(xex), report


def verify(before, after):
    """Checks the result against the input. Returns how many header bytes differ."""
    if len(after) != len(before):
        raise Refused("the file's length changed")
    if fields(after) != fields(before):
        raise Refused("the fixed part of the header changed")
    old, new = layout(before), layout(after)
    if new["encryption"] != 0:
        raise Refused("the result still says it is encrypted")
    for name in ("data_at", "security", "format_at", "blocks", "image_size", "pages", "page"):
        if old[name] != new[name]:
            raise Refused("the headers' %s changed" % name)
    security, data_at = old["security"], old["data_at"]
    if not pages_match(after, after[data_at:], new):
        raise Refused("the page hashes do not fit the program data in the result")
    if pages_match(before, before[data_at:], old):
        raise Refused("the input's page hashes fit without decrypting: it was not encrypted")
    if any(after[security + SIGNATURE[0]:security + SIGNATURE[1]]) or any(after[security + FILE_KEY[0]:security + FILE_KEY[1]]):
        raise Refused("the signature or the data key is not zero in the result")
    allowed = set(range(old["format_at"] + 4, old["format_at"] + 6)) \
        | set(range(security + SIGNATURE[0], security + SIGNATURE[1])) \
        | set(range(security + FILE_KEY[0], security + FILE_KEY[1])) \
        | set(range(security + HASH_AT, security + HASH_AT + 20))
    changed = [at for at in range(data_at) if after[at] != before[at]]
    if not set(changed) <= allowed:
        raise Refused("header bytes changed outside the encryption field, the key, the signature and the hash")
    return len(changed)


def synthetic(encrypted=True, compression=1, key=DEVELOPMENT_KEY):
    """A small made-up signed and encrypted XEX2 file laid out like Aurora's."""
    data_at, security, page = 0x1000, 0xF8, 0x10000
    blocks = [(0x18000, 0x8000), (0x10000, 0)]
    image_size = 0x40000      # the last page is not stored at all
    stream = bytes(((at * 2654435761) >> 7) & 0xFF for at in range(sum(data for data, _zeros in blocks)))
    shape = {"blocks": blocks, "image_size": image_size}
    image = loaded_image(stream, shape)
    pages = image_size // page
    entries = [None] * pages
    following = bytes(20)
    for index in range(pages - 1, -1, -1):
        entries[index] = struct.pack(">I", (1 << 4) | 1) + following
        following = hashlib.sha1(image[index * page:(index + 1) * page] + entries[index]).digest()
    format_at = security + PAGES_AT + 4 + pages * 24
    keys = [(FILE_FORMAT, format_at), (0x00010100, 0x82001000), (0x00010201, 0x82000000)]
    xex = bytearray(data_at)
    struct.pack_into(">4sIIIII", xex, 0, b"XEX2", 1, data_at, 0, security, len(keys))
    for index, (entry_key, value) in enumerate(keys):
        struct.pack_into(">II", xex, INDEX_AT + index * 8, entry_key, value)
    struct.pack_into(">II", xex, security, PAGES_AT + 4 + pages * 24, image_size)
    for at in range(security + SIGNATURE[0], security + SIGNATURE[1]):
        xex[at] = (at * 5 + 1) & 0xFF or 1
    struct.pack_into(">III", xex, security + 0x108, 0x174, 0, 0x82000000)
    xex[security + SECTION_HASH:security + SECTION_HASH + 20] = following
    data_key = bytes(range(0x30, 0x40))
    struct.pack_into(">III", xex, security + 0x178, 0xFFFFFFFF, 0xFFFFFFFF, pages)
    for index, entry in enumerate(entries):
        at = security + PAGES_AT + 4 + index * 24
        xex[at:at + 24] = entry
    struct.pack_into(">IHH", xex, format_at, 8 + len(blocks) * 8, 1 if encrypted else 0, compression)
    for index, (data, zeros) in enumerate(blocks):
        struct.pack_into(">II", xex, format_at + 8 + index * 8, data, zeros)
    if encrypted:
        xex[security + FILE_KEY[0]:security + FILE_KEY[1]] = aes("ecb", key, data_key, decrypt=False)
        body = aes("cbc", data_key, stream, decrypt=False, iv=bytes(16))
    else:
        body = stream
    xex[security + HASH_AT:security + HASH_AT + 20] = header_hash(xex)
    return bytes(xex) + body, stream


def self_test():
    checks = 0

    def expect(condition, what):
        nonlocal checks
        checks += 1
        if not condition:
            raise SystemExit("SELF-TEST FAILED: " + what)

    def refused(xex, what):
        try:
            unprotect(xex)
        except Refused:
            expect(True, what)
        else:
            expect(False, what + " was not refused")

    # AES through openssl, against the published AES-128 example (FIPS-197, appendix C.1).
    example = aes("ecb", bytes(range(16)), bytes.fromhex("00112233445566778899aabbccddeeff"), decrypt=False)
    expect(example.hex() == "69c4e0d86a7b0430d8cdb78070b4c55a", "openssl gives the published AES-128 answer")

    locked, stream = synthetic()
    result, _report = unprotect(locked)
    expect(verify(locked, result) > 0, "made-up file: result verified")
    shape = layout(result)
    expect(result[shape["data_at"]:] == stream, "program data is the original plain data")
    expect(locked[shape["data_at"]:] != stream, "the made-up input really was encrypted")
    expect(result == synthetic(encrypted=False)[0][:shape["security"] + 8] + bytes(0x100)
           + result[shape["security"] + 0x108:], "signature zeroed, start of file as an unencrypted build")
    plain_build = bytearray(synthetic(encrypted=False)[0])
    expect(result[shape["data_at"]:] == bytes(plain_build[shape["data_at"]:]), "same data as a build made without encryption")

    refused(result, "a file that is not encrypted")
    refused(synthetic(key=bytes([1]) * 16)[0], "a file locked with another key")
    refused(synthetic(compression=2)[0], "a file with another kind of compression")
    refused(b"XEX1" + locked[4:], "wrong magic")
    refused(locked[:-16], "a file that is cut short")
    damaged = bytearray(locked)
    damaged[0x5000] ^= 1
    refused(bytes(damaged), "a file with one changed byte of program data")
    damaged = bytearray(locked)
    damaged[0x40] ^= 1
    refused(bytes(damaged), "a file whose header hash does not match")

    for what, at in (("program data", 0x5000), ("page hash", 0xF8 + PAGES_AT + 4 + 30),
                     ("section hash", 0xF8 + SECTION_HASH), ("signature", 0xF8 + 0x20),
                     ("image details", 0xF8 + 0x110), ("header hash", 0xF8 + HASH_AT)):
        wrong = bytearray(result)
        wrong[at] ^= 1
        try:
            verify(locked, bytes(wrong))
        except Refused:
            expect(True, what)
        else:
            expect(False, "verify() missed a changed " + what)
    print("xex_unprotect self-test: %d checks passed" % checks)
    return 0


def main():
    if len(sys.argv) == 2 and sys.argv[1] == "--self-test":
        return self_test()
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    with open(sys.argv[1], "rb") as handle:
        before = handle.read()
    try:
        after, report = unprotect(before)
        changed = verify(before, after)
    except Refused as problem:
        raise SystemExit("%s; nothing written" % problem)
    with open(sys.argv[2], "wb") as handle:
        handle.write(after)
    for line in report:
        print(line)
    print("%d header bytes differ, %d bytes written" % (changed, len(after)))
    print("SHA-256 in:  " + hashlib.sha256(before).hexdigest())
    print("SHA-256 out: " + hashlib.sha256(after).hexdigest())
    return 0


if __name__ == "__main__":
    sys.exit(main())
