#!/usr/bin/env python3
"""Reads every instruction of the linked plugin and checks the safety rules.

    check_code.py <NightsilkStats.elf>

Fails if the code contains:
  - floating point or vector instructions (integer maths only)
  - lwarx/stwcx. style atomics, system calls or privileged instructions
  - any use of r2 or r13, which belong to the system on the console
  - 64-bit instructions anywhere but the two entry stubs
  - a word that is not an instruction at all
"""

import collections
import os
import re
import struct
import sys

import capstone
from capstone import ppc as cs_ppc

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests", "emu"))
from run_emu import Elf  # noqa: E402

FORBIDDEN = re.compile(
    r"^(f[a-z0-9]+\.?|lf[sd]u?x?|lfiw[az]x|stf[sd]u?x?|stfiwx|mffs\.?|mtfs[a-z0-9]*\.?"   # floating point
    r"|v[a-z0-9]+\.?|lv[a-z0-9]+|stv[a-z0-9]+|mfvscr|mtvscr|ds[st][a-z]*|dss[a-z]*"        # vectors
    r"|lwarx|ldarx|lbarx|lharx|stwcx\.?|stdcx\.?|stbcx\.?|sthcx\.?"                        # atomics
    r"|sc|rfi|rfid|hrfid|mtmsr|mtmsrd|mfmsr|mtspr|mfspr|mtsr|mfsr|tlb[a-z]*|slb[a-z]*"     # system
    r"|dcb[a-z]*|icbi|eieio|sync|isync|wait|attn)$")
ENTRY_STUBS = ("_start", "ns_thread_entry")
WIDE = {"std", "ld"}
OTHER_WIDE = re.compile(r"^(stdu|stdx|stdux|ldu|ldx|ldux|lwa|lwax|lwaux|rld[a-z]*\.?|sld\.?|srd\.?|srad\.?|sradi\.?"
                        r"|mulld\.?|mulhd\.?|mulhdu\.?|divd\.?|divdu\.?|extsw\.?|cntlzd\.?|cmpd|cmpld|cmpdi|cmpldi|td|tdi)$")


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    elf = Elf(sys.argv[1])
    decoder = capstone.Cs(capstone.CS_ARCH_PPC, capstone.CS_MODE_64 | capstone.CS_MODE_BIG_ENDIAN)
    decoder.detail = True

    stubs = {}
    for name in ENTRY_STUBS:
        address, size = elf.symbols[name]
        stubs[name] = (address, address + size)
    functions = sorted((value, name) for name, (value, size) in elf.symbols.items() if size)

    def where(address):
        owner = "?"
        for value, name in functions:
            if value > address:
                break
            owner = name
        return "%#x (%s)" % (address, owner)

    problems = []
    counts = collections.Counter()
    wide_in_stub = collections.Counter()
    total = 0
    for section in elf.loaded():
        if not section["flags"] & 4 or section["name"] == ".xthunks":
            continue  # not code; the import thunks are records the loader rewrites
        data = elf.bytes_of(section)
        for offset in range(0, len(data) - len(data) % 4, 4):
            address = section["addr"] + offset
            decoded = list(decoder.disasm(data[offset:offset + 4], address))
            total += 1
            if not decoded:
                (word,) = struct.unpack_from(">I", data, offset)
                problems.append("%s: %#010x is not an instruction" % (where(address), word))
                continue
            instruction = decoded[0]
            mnemonic = instruction.mnemonic.lower()
            counts[mnemonic] += 1
            text = "%s: %s %s" % (where(address), instruction.mnemonic, instruction.op_str)
            if FORBIDDEN.match(mnemonic):
                problems.append(text + "   <- not allowed")
            stub = next((name for name, (low, high) in stubs.items() if low <= address < high), None)
            if mnemonic in WIDE:
                if stub is None:
                    problems.append(text + "   <- 64-bit instruction outside the entry stubs")
                else:
                    wide_in_stub[(stub, mnemonic)] += 1
            elif OTHER_WIDE.match(mnemonic):
                problems.append(text + "   <- 64-bit instruction")
            for operand in instruction.operands:
                registers = []
                if operand.type == cs_ppc.PPC_OP_REG:
                    registers.append(operand.reg)
                elif operand.type == cs_ppc.PPC_OP_MEM:
                    registers.append(operand.mem.base)
                if cs_ppc.PPC_REG_R2 in registers or cs_ppc.PPC_REG_R13 in registers:
                    problems.append(text + "   <- uses r2 or r13")

    for name in ENTRY_STUBS:
        for mnemonic in sorted(WIDE):
            if wide_in_stub[(name, mnemonic)] != 18:
                problems.append("%s has %d %s instructions, expected 18 (r14 to r31)"
                                % (name, wide_in_stub[(name, mnemonic)], mnemonic))

    print("%d instructions read" % total)
    print("instruction kinds: " + ", ".join("%s x%d" % item for item in sorted(counts.items())))
    for problem in problems:
        print("FAIL  " + problem)
    print("code check: %s" % ("FAILED, %d problems" % len(problems) if problems else "passed"))
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
