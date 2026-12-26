#!/usr/bin/env python3
"""Runs the plugin's real PowerPC code in the unicorn emulator.

    run_emu.py <NightsilkStats.elf>

It does the kernel loader's job on the linked image: maps it at its load
address, points every import stub at a pretend kernel written here, and
gives the one imported variable a pretend kernel buffer. It then calls the
module's entry point (which calls DllMain) and, if DllMain asked for a
thread, calls that thread's start routine, as the kernel would.

What this can and cannot show is in README.md. In short: it proves
the compiled code does what the logic tests say, with big-endian 32-bit
pointers, and that it writes no memory but its own. It is not a console.
"""

import struct
import sys
import time
import traceback

from unicorn import Uc, UcError
from unicorn import UC_ARCH_PPC, UC_MODE_PPC32, UC_MODE_PPC64, UC_MODE_BIG_ENDIAN
from unicorn import UC_HOOK_CODE, UC_HOOK_MEM_WRITE, UC_HOOK_MEM_UNMAPPED, UC_HOOK_INSN_INVALID
from unicorn import ppc_const as ppc

PAGE = 0x1000
MASK32 = 0xFFFFFFFF

STACK_BASE = 0x70000000
STACK_SIZE = 0x40000
STOP_ADDRESS = 0x60000000
KERNEL_DATA = 0x80100000  # one page; ExLoadedImageName is its last 256 bytes
R2_SENTINEL = 0x0BADF00D  # never mapped: any use of r2 or r13 faults
R13_SENTINEL = 0x0BAD1300
MODULE_HANDLE = 0x80200040
MAX_INSTRUCTIONS = 20_000_000

DEVICE = "\\device\\harddisk0\\partition1"
FOLDER = "\\Device\\Harddisk0\\Partition1\\Nightsilk"
BOOT = FOLDER + "\\boot.txt"
LOG = FOLDER + "\\log.txt"
OFF = FOLDER + "\\off.txt"

STATUS_SUCCESS = 0
STATUS_NOT_IMPLEMENTED = 0xC0000002
STATUS_INVALID_HANDLE = 0xC0000008
STATUS_NO_SUCH_DEVICE = 0xC000000E
STATUS_END_OF_FILE = 0xC0000011
STATUS_NO_MEMORY = 0xC0000017
STATUS_ACCESS_DENIED = 0xC0000022
STATUS_OBJECT_NAME_NOT_FOUND = 0xC0000034
STATUS_OBJECT_NAME_COLLISION = 0xC0000035
STATUS_OBJECT_PATH_NOT_FOUND = 0xC000003A
STATUS_DISK_FULL = 0xC000007F
STATUS_FILE_IS_A_DIRECTORY = 0xC00000BA
STATUS_NOT_A_DIRECTORY = 0xC0000103

SYNCHRONIZE = 0x00100000
GENERIC_WRITE = 0x40000000
GENERIC_READ = 0x80000000
FILE_DIRECTORY_FILE = 0x01
FILE_SYNCHRONOUS_IO_NONALERT = 0x20
FILE_SUPERSEDE, FILE_OPEN, FILE_CREATE, FILE_OPEN_IF, FILE_OVERWRITE, FILE_OVERWRITE_IF = range(6)

# The imports stage 1 is allowed to have: (library, ordinal) -> name.
EXPECTED_FUNCTIONS = {
    (0, 0x00D): "ExCreateThread",
    (0, 0x05A): "KeDelayExecutionThread",
    (0, 0x084): "KeQuerySystemTime",
    (0, 0x0CF): "NtClose",
    (0, 0x0D2): "NtCreateFile",
    (0, 0x0DB): "NtFlushBuffersFile",
    (0, 0x0E7): "NtQueryFullAttributesFile",
    (0, 0x0F0): "NtReadFile",
    (0, 0x0FF): "NtWriteFile",
}
EXPECTED_VARIABLES = {(0, 0x1AF): "ExLoadedImageName"}


class Elf:
    """Just enough of a 32-bit big-endian ELF reader."""

    def __init__(self, path):
        with open(path, "rb") as handle:
            self.data = handle.read()
        if self.data[:7] != b"\x7fELF\x01\x02\x01":
            raise SystemExit("not a 32-bit big-endian ELF: " + path)
        (_type, machine, _version, self.entry, _phoff, shoff, _flags, _ehsize, _phentsize, _phnum,
         shentsize, shnum, shstrndx) = struct.unpack_from(">HHIIIIIHHHHHH", self.data, 16)
        if machine != 20:
            raise SystemExit("not a PowerPC ELF")
        raw = [struct.unpack_from(">IIIIIIIIII", self.data, shoff + i * shentsize) for i in range(shnum)]
        names = raw[shstrndx]
        self.sections = []
        for name, kind, flags, addr, offset, size, link, _info, _align, entsize in raw:
            end = self.data.index(b"\0", names[4] + name)
            self.sections.append({
                "name": self.data[names[4] + name:end].decode(), "type": kind, "flags": flags, "addr": addr,
                "offset": offset, "size": size, "link": link, "entsize": entsize})
        self.symbols = {}
        for section in self.sections:
            if section["type"] != 2:  # SHT_SYMTAB
                continue
            strings = self.sections[section["link"]]
            for i in range(section["size"] // 16):
                name, value, size, _info, _other, _shndx = struct.unpack_from(
                    ">IIIBBH", self.data, section["offset"] + i * 16)
                end = self.data.index(b"\0", strings["offset"] + name)
                text = self.data[strings["offset"] + name:end].decode()
                if text:
                    self.symbols[text] = (value, size)

    def loaded(self):
        return [s for s in self.sections if s["flags"] & 2 and s["size"]]

    def section(self, name):
        for section in self.sections:
            if section["name"] == name:
                return section
        return None

    def bytes_of(self, section):
        if section["type"] == 8:  # SHT_NOBITS
            return bytes(section["size"])
        return self.data[section["offset"]:section["offset"] + section["size"]]


class PowerCut(Exception):
    pass


class Console:
    """The pretend console: a hard drive, a clock and a kernel."""

    def __init__(self):
        self.drive = True
        self.files = {}   # lower-case path -> bytearray
        self.dirs = set()
        self.unix_at_load = 1798318981  # 2026-12-26 21:03:01 UTC
        self.image = b"\\Device\\Harddisk0\\Partition1\\Aurora\\Aurora.xex\0"
        self.fail_writes = set()        # lower-case paths whose writes fail
        self.fail_thread = False
        self.power_on()

    def power_on(self):
        self.clock_ms = 0
        self.power_cut_ms = None
        self.handles = {}
        self.next_handle = 0x1000
        self.journal = []       # (what, path, offset, length, clock_ms)
        self.threads = []       # (start, context, stack, flags, system_routine)
        self.calls = []         # import names, in order
        self.problems = []      # things the plugin must never do

    # -- helpers ---------------------------------------------------------
    def put(self, path, data):
        self.dirs.add(FOLDER.lower())
        self.files[path.lower()] = bytearray(data)

    def get(self, path):
        data = self.files.get(path.lower())
        return None if data is None else bytes(data)

    def filetime(self):
        return (self.unix_at_load + self.clock_ms // 1000) * 10_000_000 + 116444736000000000

    def _path(self, emu, attributes):
        root, name, _flags = struct.unpack(">III", emu.read(attributes, 12))
        length, _maximum, buffer = struct.unpack(">HHI", emu.read(name, 8))
        if root != 0:
            self.problems.append("a file was opened relative to a handle")
        return emu.read(buffer, length).decode("latin-1")

    def _inside(self, path):
        lower = path.lower()
        return self.drive and (lower == DEVICE or lower.startswith(DEVICE + "\\"))

    # -- imports ---------------------------------------------------------
    def ExCreateThread(self, emu):
        handle_at, stack, id_at, system_routine, start, context, flags = emu.args(7)
        if self.fail_thread:
            return STATUS_NO_MEMORY
        self.threads.append((start, context, stack, flags, system_routine))
        handle = self._new_handle({"kind": "thread"})
        emu.write(handle_at, struct.pack(">I", handle))
        if id_at:
            emu.write(id_at, struct.pack(">I", 0x100 + len(self.threads)))
        return STATUS_SUCCESS

    def KeDelayExecutionThread(self, emu):
        mode, alertable, interval_at = emu.args(3)
        (interval,) = struct.unpack(">q", emu.read(interval_at, 8))
        if (mode & 0xFF) != 0 or (alertable & 0xFF) != 0:
            self.problems.append("KeDelayExecutionThread: not a plain kernel-mode wait")
        if interval >= 0 or interval < -600_000_000:
            self.problems.append("KeDelayExecutionThread: interval %d is not a relative wait of 60 s or less" % interval)
            interval = -1
        milliseconds = -interval // 10_000
        if self.power_cut_ms is not None and self.clock_ms + milliseconds >= self.power_cut_ms:
            self.clock_ms = self.power_cut_ms
            raise PowerCut()
        self.clock_ms += milliseconds
        return STATUS_SUCCESS

    def KeQuerySystemTime(self, emu):
        (time_at,) = emu.args(1)
        emu.write(time_at, struct.pack(">Q", self.filetime()))
        return None

    def _new_handle(self, record):
        self.next_handle += 4
        self.handles[self.next_handle] = record
        return self.next_handle

    def NtCreateFile(self, emu):
        handle_at, access, attributes, io_at, _allocation, _file_attributes, _share, disposition = emu.args(8)
        # The ninth argument: the import stub puts it at 0x54 of its frame.
        (options,) = struct.unpack(">I", emu.read(emu.sp() + 0x54, 4))
        path = self._path(emu, attributes)
        lower = path.lower()
        if not (options & FILE_SYNCHRONOUS_IO_NONALERT) or not (access & SYNCHRONIZE):
            self.problems.append("NtCreateFile(%s): not opened for synchronous I/O" % path)
        if not self._inside(path):
            return STATUS_NO_SUCH_DEVICE
        if not lower.startswith(FOLDER.lower()):
            self.problems.append("touched a path outside the Nightsilk folder: " + path)
        parent = lower.rsplit("\\", 1)[0]
        if parent != DEVICE and parent not in self.dirs:
            return STATUS_OBJECT_PATH_NOT_FOUND
        information = 1  # FILE_OPENED
        if options & FILE_DIRECTORY_FILE:
            if lower in self.files:
                return STATUS_NOT_A_DIRECTORY
            if lower not in self.dirs:
                if disposition not in (FILE_CREATE, FILE_OPEN_IF):
                    return STATUS_OBJECT_NAME_NOT_FOUND
                self.dirs.add(lower)
                self.journal.append(("mkdir", path, 0, 0, self.clock_ms))
                information = 2
            elif disposition == FILE_CREATE:
                return STATUS_OBJECT_NAME_COLLISION
            record = {"kind": "dir", "path": lower, "access": access}
        else:
            if lower in self.dirs:
                return STATUS_FILE_IS_A_DIRECTORY
            exists = lower in self.files
            if disposition in (FILE_OPEN, FILE_OVERWRITE) and not exists:
                return STATUS_OBJECT_NAME_NOT_FOUND
            if disposition == FILE_CREATE and exists:
                return STATUS_OBJECT_NAME_COLLISION
            if disposition in (FILE_SUPERSEDE, FILE_OVERWRITE, FILE_OVERWRITE_IF) or not exists:
                if lower in self.fail_writes:
                    return STATUS_ACCESS_DENIED
                self.journal.append(("create" if not exists else "truncate", path, 0, 0, self.clock_ms))
                self.files[lower] = bytearray()
                information = 2 if not exists else 3
            record = {"kind": "file", "path": lower, "access": access}
        emu.write(handle_at, struct.pack(">I", self._new_handle(record)))
        emu.write(io_at, struct.pack(">II", STATUS_SUCCESS, information))
        return STATUS_SUCCESS

    def _file(self, handle, access):
        record = self.handles.get(handle)
        if record is None or record["kind"] != "file":
            self.problems.append("file call on a handle that is not an open file")
            return None, STATUS_INVALID_HANDLE
        if not (record["access"] & access):
            self.problems.append("file call without the access it needs")
            return None, STATUS_ACCESS_DENIED
        return record, STATUS_SUCCESS

    def NtWriteFile(self, emu):
        handle, event, apc, _context, io_at, buffer, length, offset_at = emu.args(8)
        record, status = self._file(handle, GENERIC_WRITE)
        if record is None:
            return status
        if event or apc or not offset_at:
            self.problems.append("NtWriteFile: not a plain write at a given offset")
            return STATUS_NOT_IMPLEMENTED
        (offset,) = struct.unpack(">q", emu.read(offset_at, 8))
        if record["path"] in self.fail_writes:
            emu.write(io_at, struct.pack(">II", STATUS_DISK_FULL, 0))
            return STATUS_DISK_FULL
        data = self.files[record["path"]]
        if offset < 0 or offset > len(data):
            self.problems.append("NtWriteFile: wrote past the end of %s" % record["path"])
            return STATUS_NOT_IMPLEMENTED
        if length > 4096:
            self.problems.append("NtWriteFile: one write of %d bytes" % length)
        data[offset:offset + length] = emu.read(buffer, length)
        self.journal.append(("write", record["path"], offset, length, self.clock_ms))
        emu.write(io_at, struct.pack(">II", STATUS_SUCCESS, length))
        return STATUS_SUCCESS

    def NtReadFile(self, emu):
        handle, event, apc, _context, io_at, buffer, length, offset_at = emu.args(8)
        record, status = self._file(handle, GENERIC_READ)
        if record is None:
            return status
        if event or apc or not offset_at:
            self.problems.append("NtReadFile: not a plain read at a given offset")
            return STATUS_NOT_IMPLEMENTED
        (offset,) = struct.unpack(">q", emu.read(offset_at, 8))
        data = self.files[record["path"]]
        if offset >= len(data):
            emu.write(io_at, struct.pack(">II", STATUS_END_OF_FILE, 0))
            return STATUS_END_OF_FILE
        chunk = bytes(data[offset:offset + length])
        emu.check_own_memory(buffer, length, "NtReadFile buffer")
        emu.write(buffer, chunk)
        emu.write(io_at, struct.pack(">II", STATUS_SUCCESS, len(chunk)))
        return STATUS_SUCCESS

    def NtFlushBuffersFile(self, emu):
        handle, io_at = emu.args(2)
        record, status = self._file(handle, GENERIC_WRITE)
        if record is None:
            return status
        emu.write(io_at, struct.pack(">II", STATUS_SUCCESS, 0))
        return STATUS_SUCCESS

    def NtClose(self, emu):
        (handle,) = emu.args(1)
        if handle not in self.handles:
            self.problems.append("NtClose on a handle that is not open")
            return STATUS_INVALID_HANDLE
        del self.handles[handle]
        return STATUS_SUCCESS

    def NtQueryFullAttributesFile(self, emu):
        attributes, information_at = emu.args(2)
        path = self._path(emu, attributes)
        lower = path.lower()
        if not self._inside(path):
            return STATUS_NO_SUCH_DEVICE
        if lower in self.dirs:
            size, flags = 0, 0x10
        elif lower in self.files:
            size, flags = len(self.files[lower]), 0x80
        else:
            return STATUS_OBJECT_NAME_NOT_FOUND
        emu.check_own_memory(information_at, 0x38, "NtQueryFullAttributesFile result")
        emu.write(information_at, struct.pack(">QQQQQQII", 0, 0, 0, 0, (size + 0x3FFF) & ~0x3FFF, size, flags, 0))
        return STATUS_SUCCESS


class Emulator:
    """One load of the module: fresh memory, as after a power-on."""

    mode_note = None

    def __init__(self, elf, console):
        self.elf = elf
        self.console = console
        self.errors = []
        self.uc, self.wide = self._cpu()
        uc = self.uc

        loaded = elf.loaded()
        base = min(s["addr"] for s in loaded) & ~(PAGE - 1)
        base -= PAGE  # the page of headers below the code
        end = (max(s["addr"] + s["size"] for s in loaded) + PAGE - 1) & ~(PAGE - 1)
        self.image = (base, end)
        uc.mem_map(base, end - base)
        self.writable = []
        for section in loaded:
            uc.mem_write(section["addr"], elf.bytes_of(section))
            if section["flags"] & 1:
                self.writable.append((section["addr"], section["addr"] + section["size"]))
        uc.mem_map(STACK_BASE, STACK_SIZE)
        uc.mem_map(STOP_ADDRESS, PAGE)
        uc.mem_map(KERNEL_DATA, PAGE)
        self.image_name_at = KERNEL_DATA + PAGE - 256
        name = console.image[:256]
        uc.mem_write(self.image_name_at, name + b"\xEE" * (256 - len(name)) if len(name) < 256 else name)

        # Import stubs: 16-byte thunks whose first word names the import.
        self.thunks = {}
        thunks = elf.section(".xthunks")
        if thunks is not None:
            data = elf.bytes_of(thunks)
            for offset in range(0, len(data), 16):
                (record,) = struct.unpack_from(">I", data, offset)
                self.thunks[thunks["addr"] + offset] = ((record >> 16) & 0xFF, record & 0xFFFF)
            uc.hook_add(UC_HOOK_CODE, self._on_thunk, begin=thunks["addr"], end=thunks["addr"] + len(data) - 1)
        # Imported variables: 4-byte slots that receive the export's address.
        self.variables = {}
        slots = elf.section(".xvars")
        if slots is not None:
            data = elf.bytes_of(slots)
            for offset in range(0, len(data), 4):
                (record,) = struct.unpack_from(">I", data, offset)
                key = ((record >> 16) & 0xFF, record & 0xFFFF)
                self.variables[slots["addr"] + offset] = key
                if key == (0, 0x1AF):
                    uc.mem_write(slots["addr"] + offset, struct.pack(">I", self.image_name_at))
                else:
                    self.errors.append("unexpected imported variable %r" % (key,))

        uc.hook_add(UC_HOOK_MEM_WRITE, self._on_write)
        uc.hook_add(UC_HOOK_MEM_UNMAPPED, self._on_unmapped)
        uc.hook_add(UC_HOOK_INSN_INVALID, self._on_invalid)
        self.power_cut = False

        if not self.wide:
            self._narrow_entries()

    # -- CPU ---------------------------------------------------------------
    def _cpu(self):
        """A 64-bit PowerPC in 32-bit mode like the console's, if unicorn can."""
        try:
            uc = Uc(UC_ARCH_PPC, UC_MODE_PPC64 | UC_MODE_BIG_ENDIAN)
            uc.reg_write(ppc.UC_PPC_REG_MSR, uc.reg_read(ppc.UC_PPC_REG_MSR) & ~(1 << 63))
            uc.mem_map(0x90000000, PAGE)
            # lis r3,0x9000; ori r3,r3,0x100; lwz r4,0(r3); std r4,8(r3); ld r5,8(r3)
            uc.mem_write(0x90000000, struct.pack(">5I", 0x3C609000, 0x60630100, 0x80830000, 0xF8830008, 0xE8A30008))
            uc.mem_write(0x90000100, struct.pack(">I", 0x12345678))
            uc.emu_start(0x90000000, 0x90000014, count=16)
            if uc.reg_read(ppc.UC_PPC_REG_5) == 0x12345678 and uc.reg_read(ppc.UC_PPC_REG_3) & MASK32 == 0x90000100:
                uc.mem_unmap(0x90000000, PAGE)
                Emulator.mode_note = "64-bit PowerPC CPU in 32-bit mode, as on the console"
                return uc, True
        except UcError:
            pass
        Emulator.mode_note = ("32-bit PowerPC CPU; the 64-bit register saves in the two entry stubs "
                              "were swapped for 32-bit ones for this run")
        return Uc(UC_ARCH_PPC, UC_MODE_PPC32 | UC_MODE_BIG_ENDIAN), False

    def _narrow_entries(self):
        """32-bit CPU only: std/ld rN,D(r1) in the entry stubs become stw/lwz rN,D+4(r1)."""
        changed = 0
        for name in ("_start", "ns_thread_entry"):
            address, size = self.elf.symbols[name]
            for at in range(address, address + size, 4):
                (word,) = struct.unpack(">I", self.uc.mem_read(at, 4))
                opcode, rest, low = word >> 26, word & 0x03FF0000, word & 0xFFFF
                if opcode == 62 and low & 3 == 0:    # std
                    word = (36 << 26) | rest | ((low & 0xFFFC) + 4)
                elif opcode == 58 and low & 3 == 0:  # ld
                    word = (32 << 26) | rest | ((low & 0xFFFC) + 4)
                else:
                    continue
                self.uc.mem_write(at, struct.pack(">I", word))
                changed += 1
        if changed != 72:
            self.errors.append("expected 72 64-bit register saves in the entry stubs, found %d" % changed)

    # -- memory and registers ------------------------------------------------
    def reg(self, number):
        return self.uc.reg_read(ppc.UC_PPC_REG_0 + number)

    def set_reg(self, number, value):
        self.uc.reg_write(ppc.UC_PPC_REG_0 + number, value)

    def sp(self):
        return self.reg(1) & MASK32

    def args(self, count):
        return [self.reg(3 + i) & MASK32 for i in range(count)]

    def read(self, address, length):
        return bytes(self.uc.mem_read(address & MASK32, length))

    def write(self, address, data):
        self.check_own_memory(address, len(data), "a kernel result")
        self.uc.mem_write(address & MASK32, bytes(data))

    def _own(self, address, length):
        address &= MASK32
        if STACK_BASE <= address and address + length <= STACK_BASE + STACK_SIZE:
            return True
        return any(low <= address and address + length <= high for low, high in self.writable)

    def check_own_memory(self, address, length, what):
        if not self._own(address, length):
            self.errors.append("%s points outside the plugin's own memory: %#x" % (what, address & MASK32))

    # -- hooks -------------------------------------------------------------
    def _on_thunk(self, uc, address, _size, _user):
        key = self.thunks.get(address)
        if key is None:
            return  # the nop/nop/blr words after a record; never reached
        name = EXPECTED_FUNCTIONS.get(key)
        try:
            if name is None:
                self.errors.append("call to an import that stage 1 must not have: library %d ordinal %#x" % key)
                result = STATUS_NOT_IMPLEMENTED
            else:
                self.console.calls.append(name)
                result = getattr(self.console, name)(self)
        except PowerCut:
            self.power_cut = True
            uc.emu_stop()
            return
        except Exception:  # a bug in this harness, or a wild pointer from the plugin
            self.errors.append("pretend kernel failed in %s:\n%s" % (name, traceback.format_exc()))
            uc.emu_stop()
            return
        if result is not None:
            # NTSTATUS comes back sign-extended in the 64-bit register.
            if self.wide and result & 0x80000000:
                result |= 0xFFFFFFFF00000000
            self.set_reg(3, result)
        uc.reg_write(ppc.UC_PPC_REG_PC, uc.reg_read(ppc.UC_PPC_REG_LR) & MASK32)

    def _on_write(self, _uc, _access, address, size, _value, _user):
        if not self._own(address, size):
            self.errors.append("wrote %d bytes outside its own memory at %#x" % (size, address & MASK32))

    def _on_unmapped(self, uc, _access, address, size, _value, _user):
        self.errors.append("touched unmapped memory at %#x (%d bytes), pc %#x"
                           % (address & MASK32, size, uc.reg_read(ppc.UC_PPC_REG_PC) & MASK32))
        return False

    def _on_invalid(self, uc, _user):
        self.errors.append("invalid instruction at %#x" % (uc.reg_read(ppc.UC_PPC_REG_PC) & MASK32))
        return False

    # -- calling into the module ---------------------------------------------
    def call(self, address, arguments, stack_top):
        """Calls a function the way the kernel would. Returns r3, or None after a power cut."""
        uc = self.uc
        high = 0xA5A5A5A500000000 if self.wide else 0
        saved = {}
        for number in range(14, 32):
            saved[number] = high | (0x00C0DE00 + number)
            self.set_reg(number, saved[number])
        self.set_reg(2, R2_SENTINEL)
        self.set_reg(13, R13_SENTINEL)
        stack = stack_top - 0x100
        uc.mem_write(stack, bytes(0x100))
        self.set_reg(1, stack)
        for index, value in enumerate(arguments):
            self.set_reg(3 + index, value)
        uc.reg_write(ppc.UC_PPC_REG_LR, STOP_ADDRESS)
        try:
            uc.emu_start(address, STOP_ADDRESS, count=MAX_INSTRUCTIONS)
        except UcError as error:
            self.errors.append("the emulator stopped: %s, pc %#x" % (error, uc.reg_read(ppc.UC_PPC_REG_PC) & MASK32))
            return None
        if self.power_cut or self.errors:
            return None
        if uc.reg_read(ppc.UC_PPC_REG_PC) & MASK32 != STOP_ADDRESS:
            self.errors.append("did not return within %d instructions" % MAX_INSTRUCTIONS)
            return None
        if self.sp() != stack:
            self.errors.append("returned with the stack pointer moved")
        if self.reg(2) != R2_SENTINEL or self.reg(13) != R13_SENTINEL:
            self.errors.append("changed r2 or r13, which belong to the system")
        for number in range(14, 32):
            if self.reg(number) != saved[number]:
                self.errors.append("returned with r%d changed (%#x, was %#x)" % (number, self.reg(number), saved[number]))
        return self.reg(3) & MASK32


# ---- one power-on ---------------------------------------------------------------

class Results:
    def __init__(self):
        self.failures = []
        self.checks = 0
        self.imports_used = set()

    def check(self, condition, what):
        self.checks += 1
        if not condition:
            self.failures.append(what)


def boot(elf, console, results, power_cut_ms=None, what="boot"):
    """Loads the module and runs its thread. Returns 'done', 'cut' or 'no thread'."""
    console.power_on()
    console.power_cut_ms = power_cut_ms
    emu = Emulator(elf, console)
    thread_entry = elf.symbols["ns_thread_entry"][0]

    result = emu.call(elf.entry, [MODULE_HANDLE, 1, 0], STACK_BASE + STACK_SIZE // 2)
    results.check(not emu.errors, "%s: DllMain: %s" % (what, "; ".join(emu.errors)))
    results.check(result == 1, "%s: DllMain returned %r, not TRUE" % (what, result))
    results.check(console.clock_ms == 0, "%s: DllMain waited" % what)
    expected_calls = ["ExCreateThread"] if console.fail_thread else ["ExCreateThread", "NtClose"]
    results.check(console.calls == expected_calls, "%s: DllMain made these calls: %r" % (what, console.calls))
    results.check(not console.journal, "%s: DllMain touched the drive" % what)
    outcome = "no thread"
    if console.threads:
        start, context, stack, flags, system_routine = console.threads[0]
        results.check(len(console.threads) == 1, "%s: more than one thread" % what)
        results.check(start == thread_entry, "%s: the thread does not start at ns_thread_entry" % what)
        results.check(flags == 0 and system_routine == 0 and context == 0 and stack == 0x10000,
                      "%s: thread made with flags %#x, stack %#x" % (what, flags, stack))
        returned = emu.call(start, [context], STACK_BASE + STACK_SIZE)
        results.check(not emu.errors, "%s: thread: %s" % (what, "; ".join(emu.errors)))
        outcome = "cut" if emu.power_cut else "done"
        results.check(emu.power_cut or returned is not None, "%s: the thread did not return" % what)
    if outcome != "cut":
        results.check(not console.handles, "%s: %d handles left open" % (what, len(console.handles)))
    results.check(not console.problems, "%s: %s" % (what, "; ".join(console.problems)))
    for kind, path, _offset, _length, _when in console.journal:
        results.check(path.lower().startswith(FOLDER.lower()), "%s: %s outside the folder: %s" % (what, kind, path))
    writes = [entry for entry in console.journal if entry[0] == "write"]
    results.check(len(writes) <= 3, "%s: %d writes in one start" % (what, len(writes)))
    results.check(all(entry[4] >= 30000 for entry in console.journal), "%s: touched the drive before 30 s" % what)
    results.imports_used.update(console.calls)
    return outcome


def boot_line(fails, boots):
    return ("NSBOOT1 fails=%d boots=%06d  \r\n" % (fails, boots)).encode()


def log_line(boots, unix, image):
    if unix is None:
        stamp = "0000-00-00 00:00:00"
    else:
        stamp = time.strftime("%Y-%m-%d %H:%M:%S", time.gmtime(unix))
    text = "#%06d %sZ NS stage1 ok img=%s" % (boots, stamp, image)
    return (text[:126].ljust(126) + "\r\n").encode("latin-1")


def blank_log():
    return (b" " * 126 + b"\r\n") * 32


AURORA = "\\Device\\Harddisk0\\Partition1\\Aurora\\Aurora.xex"


# ---- scenarios ---------------------------------------------------------------------

def scenario_first_boot(elf, r):
    con = Console()
    r.check(boot(elf, con, r) == "done", "first boot did not finish")
    r.check(con.clock_ms == 120000, "first boot: finished at %d ms, not 120000" % con.clock_ms)
    r.check(con.get(BOOT) == boot_line(0, 1), "first boot: boot.txt is %r" % con.get(BOOT))
    want = bytearray(blank_log())
    want[128:256] = log_line(1, con.unix_at_load + 30, AURORA)
    r.check(con.get(LOG) == bytes(want), "first boot: log.txt is not one line in slot 1")
    r.check(sorted(con.files) == sorted([BOOT.lower(), LOG.lower()]), "first boot: files are %r" % sorted(con.files))
    kinds = [(e[0], e[1].lower(), e[2], e[3], e[4]) for e in con.journal]
    r.check(kinds == [
        ("mkdir", FOLDER.lower(), 0, 0, 30000),
        ("create", BOOT.lower(), 0, 0, 30000), ("write", BOOT.lower(), 0, 32, 30000),
        ("create", LOG.lower(), 0, 0, 30000), ("write", LOG.lower(), 0, 4096, 30000),
        ("write", BOOT.lower(), 0, 32, 120000)], "first boot: drive activity was %r" % kinds)


def scenario_many_boots(elf, r):
    con = Console()
    for number in range(1, 71):
        con.unix_at_load += 3600
        r.check(boot(elf, con, r, what="boot %d" % number) == "done", "boot %d did not finish" % number)
        r.check(con.get(BOOT) == boot_line(0, number), "boot %d: boot.txt is %r" % (number, con.get(BOOT)))
        log = con.get(LOG)
        r.check(log is not None and len(log) == 4096, "boot %d: log.txt is not 4096 bytes" % number)
        slot = number % 32
        r.check(log[slot * 128:slot * 128 + 128] == log_line(number, con.unix_at_load + 30, AURORA),
                "boot %d: its log line is wrong" % number)
        if number > 1:
            writes = [e for e in con.journal if e[0] == "write" and e[1].lower() == LOG.lower()]
            r.check(writes == [("write", LOG.lower(), slot * 128, 128, 30000)],
                    "boot %d: log.txt was not changed by one 128-byte write in place: %r" % (number, writes))
            previous = (number - 1) % 32
            r.check(log[previous * 128:previous * 128 + 8] == b"#%06d " % (number - 1),
                    "boot %d: the line before it is gone" % number)
        r.check(len(con.files) == 2, "boot %d: %d files" % (number, len(con.files)))


def scenario_missing_drive(elf, r):
    con = Console()
    con.drive = False
    r.check(boot(elf, con, r) == "done", "missing drive: did not finish")
    r.check(not con.files and not con.dirs and not con.journal, "missing drive: something was written")
    r.check(con.clock_ms == 30000, "missing drive: kept waiting after giving up")
    r.check(con.calls.count("NtCreateFile") == 1, "missing drive: tried the drive more than once")


def scenario_off_switch(elf, r):
    con = Console()
    con.put(OFF, b"")
    con.put(BOOT, boot_line(1, 41))
    r.check(boot(elf, con, r) == "done", "off.txt: did not finish")
    r.check(not con.journal and con.get(BOOT) == boot_line(1, 41) and con.get(LOG) is None,
            "off.txt: something was written")
    del con.files[OFF.lower()]
    r.check(boot(elf, con, r) == "done" and con.get(BOOT) == boot_line(0, 42), "off.txt removed: did not run")


def scenario_damaged_files(elf, r):
    rubbish = bytes((i * 131 + 17) & 0xFF for i in range(9000))
    for bad in (b"", b"x", boot_line(0, 1)[:-1], boot_line(0, 1) + b"\n", b"NSBOOT2 fails=0 boots=000001  \r\n",
                b"NSBOOT1 fails=x boots=000001  \r\n", rubbish[:32], rubbish):
        con = Console()
        con.put(BOOT, bad)
        r.check(boot(elf, con, r, what="damaged boot.txt") == "done", "damaged boot.txt: did not finish")
        r.check(con.get(BOOT) == boot_line(0, 1), "damaged boot.txt %r...: became %r" % (bad[:12], con.get(BOOT)))
    for size in (0, 1, 127, 128, 4095, 4097, 9000):
        con = Console()
        con.put(LOG, rubbish[:size])
        r.check(boot(elf, con, r, what="damaged log.txt") == "done", "damaged log.txt: did not finish")
        want = bytearray(blank_log())
        want[128:256] = log_line(1, con.unix_at_load + 30, AURORA)
        r.check(con.get(LOG) == bytes(want), "log.txt of %d bytes was not replaced by a fresh one" % size)
    con = Console()
    con.put(LOG, rubbish[:4096])
    boot(elf, con, r, what="rubbish log.txt")
    want = bytearray(rubbish[:4096])
    want[128:256] = log_line(1, con.unix_at_load + 30, AURORA)
    r.check(con.get(LOG) == bytes(want), "rubbish log.txt of the right size: more than one line changed")


def scenario_failed_starts(elf, r):
    con = Console()
    r.check(boot(elf, con, r, power_cut_ms=60000) == "cut", "failed start 1: was not cut")
    r.check(con.get(BOOT) == boot_line(1, 1), "failed start 1: boot.txt is %r" % con.get(BOOT))
    r.check(boot(elf, con, r, power_cut_ms=60000) == "cut", "failed start 2: was not cut")
    r.check(con.get(BOOT) == boot_line(2, 2), "failed start 2: boot.txt is %r" % con.get(BOOT))
    log_before = con.get(LOG)
    for attempt in range(3):
        r.check(boot(elf, con, r, what="guarded start") == "done", "guarded start: did not finish")
        r.check(not con.journal, "guarded start %d: wrote to the drive" % attempt)
        r.check(con.clock_ms == 30000, "guarded start %d: did not stop at once" % attempt)
        r.check(con.get(BOOT) == boot_line(2, 2) and con.get(LOG) == log_before, "guarded start: files changed")
    del con.files[BOOT.lower()]
    r.check(boot(elf, con, r) == "done" and con.get(BOOT) == boot_line(0, 1), "boot.txt deleted: did not run again")
    r.check(boot(elf, con, r, power_cut_ms=45000) == "cut" and con.get(BOOT) == boot_line(1, 2), "one failed start")
    r.check(boot(elf, con, r) == "done" and con.get(BOOT) == boot_line(0, 3), "a good start did not clear the count")
    r.check(boot(elf, con, r, power_cut_ms=10000) == "cut" and not con.journal and con.get(BOOT) == boot_line(0, 3),
            "power lost in the first 30 s: something was touched")


def scenario_failed_calls(elf, r):
    con = Console()
    con.fail_writes.add(BOOT.lower())
    r.check(boot(elf, con, r, what="boot.txt cannot be written") == "done", "unwritable boot.txt: did not finish")
    r.check(not con.files and con.clock_ms == 30000, "unwritable boot.txt: carried on anyway")

    con = Console()
    con.fail_writes.add(LOG.lower())
    r.check(boot(elf, con, r, what="log.txt cannot be written") == "done", "unwritable log.txt: did not finish")
    r.check(con.get(LOG) is None and con.get(BOOT) == boot_line(0, 1), "unwritable log.txt: count not cleared")

    con = Console()
    con.fail_thread = True
    r.check(boot(elf, con, r, what="no thread") == "no thread", "failed ExCreateThread: a thread ran")
    r.check(not con.journal and not con.files, "failed ExCreateThread: something was written")


def scenario_odd_names_and_clocks(elf, r):
    con = Console()
    con.image = b"A" * 256  # no terminator: reading byte 257 would leave the pretend kernel's page
    r.check(boot(elf, con, r, what="unterminated name") == "done", "unterminated name: did not finish")
    r.check(con.get(LOG)[128:256] == log_line(1, con.unix_at_load + 30, "A" * 99), "unterminated name: wrong line")

    con = Console()
    con.image = b"\x01\xff\x7f game\tname.xex\0"
    boot(elf, con, r, what="odd name")
    r.check(con.get(LOG)[128:256] == log_line(1, con.unix_at_load + 30, "??? game?name.xex"), "odd name: wrong line")

    con = Console()
    con.unix_at_load = -11644473600 + 5  # the year 1601: before anything the plugin can show
    boot(elf, con, r, what="clock at 1601")
    r.check(con.get(LOG)[128:256] == log_line(1, None, AURORA), "clock at 1601: wrong line")

    con = Console()
    con.unix_at_load = 0x1_0000_0000  # past 2106
    boot(elf, con, r, what="clock past 2106")
    r.check(con.get(LOG)[128:256] == log_line(1, None, AURORA), "clock past 2106: wrong line")


def scenario_unload(elf, r):
    con = Console()
    con.power_on()
    emu = Emulator(elf, con)
    result = emu.call(elf.entry, [MODULE_HANDLE, 0, 0], STACK_BASE + STACK_SIZE // 2)
    r.check(result == 1 and not emu.errors and not con.calls, "DLL_PROCESS_DETACH: did something (%r)" % con.calls)


SCENARIOS = [
    ("first boot", scenario_first_boot),
    ("70 boots in a row", scenario_many_boots),
    ("missing hard drive", scenario_missing_drive),
    ("off.txt", scenario_off_switch),
    ("damaged files", scenario_damaged_files),
    ("two failed starts", scenario_failed_starts),
    ("failed kernel calls", scenario_failed_calls),
    ("odd program names and clocks", scenario_odd_names_and_clocks),
    ("module unload", scenario_unload),
]


def main():
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    elf = Elf(sys.argv[1])
    print("image entry %#x, thread entry %#x" % (elf.entry, elf.symbols["ns_thread_entry"][0]))
    failed = 0
    used = set()
    for name, scenario in SCENARIOS:
        results = Results()
        try:
            scenario(elf, results)
        except Exception:
            results.failures.append("the test itself broke:\n" + traceback.format_exc())
        used |= results.imports_used
        print("%s  %-32s %d checks" % ("FAIL" if results.failures else "PASS", name, results.checks))
        for failure in results.failures[:12]:
            print("      " + failure)
        failed += bool(results.failures)
    print("CPU: " + str(Emulator.mode_note))
    unused = sorted(set(EXPECTED_FUNCTIONS.values()) - used)
    print("imports called: " + ", ".join(sorted(used)))
    if unused:
        print("FAIL  imports never called by any scenario: " + ", ".join(unused))
        failed += 1
    print("emulation: %d of %d scenarios passed" % (len(SCENARIOS) - failed, len(SCENARIOS)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
