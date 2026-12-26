#!/usr/bin/env python3
"""Runs the plugin's real PowerPC code in the unicorn emulator.

    run_emu.py <NightsilkStats.elf>

It does the kernel loader's job on the linked image: maps it at its load
address, points every import stub at a pretend kernel written here, and
gives the one imported variable a pretend kernel buffer. It then calls the
module's entry point (which calls DllMain) and, if DllMain asked for a
thread, calls that thread's start routine, as the kernel would.

The pretend console has a hard drive, a clock, sensors that follow a known
formula and a schedule of which program is on screen when. The contents
the files should end up with are worked out here in Python, separately
from the plugin's C, and compared byte for byte.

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
THREAD_STACK = 0x10000    # what DllMain asks ExCreateThread for
STACK_ALLOWED = 0xC000    # the deepest the thread may go: three quarters of it
STOP_ADDRESS = 0x60000000
KERNEL_DATA = 0x80100000  # one page; ExLoadedImageName is its last 256 bytes
R2_SENTINEL = 0x0BADF00D  # never mapped: any use of r2 or r13 faults
R13_SENTINEL = 0x0BAD1300
MODULE_HANDLE = 0x80200040
MAX_INSTRUCTIONS = 20_000_000
THREAD_TIMEOUT_US = 600 * 1_000_000

DEVICE = "\\device\\harddisk0\\partition1"
FOLDER = "\\Device\\Harddisk0\\Partition1\\Nightsilk"
BOOT = FOLDER + "\\boot.txt"
LOG = FOLDER + "\\log.txt"
OFF = FOLDER + "\\off.txt"
SENS = FOLDER + "\\sens.txt"
GAMES = FOLDER + "\\games.txt"
NOW = FOLDER + "\\now.txt"
TICKER_TAIL = "\\Plugins\\WebRoot\\nightsilk.xml"
FIXED_SIZES = {BOOT.lower(): 32, LOG.lower(): 4096, SENS.lower(): 32, GAMES.lower(): 32000, NOW.lower(): 720}

STATUS_SUCCESS = 0
STATUS_NOT_IMPLEMENTED = 0xC0000002
STATUS_INVALID_HANDLE = 0xC0000008
STATUS_INVALID_PARAMETER = 0xC000000D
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

# The imports stage 2 is allowed to have: (library, ordinal) -> name.
# Library 0 is xboxkrnl.exe, library 1 is xam.xex.
EXPECTED_FUNCTIONS = {
    (0, 0x00D): "ExCreateThread",
    (0, 0x029): "HalSendSMCMessage",
    (0, 0x05A): "KeDelayExecutionThread",
    (0, 0x084): "KeQuerySystemTime",
    (0, 0x0C6): "MmQueryStatistics",
    (0, 0x0CF): "NtClose",
    (0, 0x0D2): "NtCreateFile",
    (0, 0x0DB): "NtFlushBuffersFile",
    (0, 0x0E7): "NtQueryFullAttributesFile",
    (0, 0x0F0): "NtReadFile",
    (0, 0x0FF): "NtWriteFile",
    (0, 0x209): "NicGetStats",
    (1, 0x1CF): "XamGetCurrentTitleId",
}
EXPECTED_VARIABLES = {(0, 0x1AF): "ExLoadedImageName"}

AURORA = "\\Device\\Harddisk0\\Partition1\\Aurora\\Aurora.xex"
AURORA_TICKER = "\\Device\\Harddisk0\\Partition1\\Aurora" + TICKER_TAIL
AURORA_TITLE = 0xFFFF0055
HALO = "\\Device\\Harddisk0\\Partition1\\Games\\Halo 3\\default.xex"
HALO_TITLE = 0x4D5307E6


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


def sensors(ms):
    """What the pretend sensors read at a given time: SMC reply, memory pages, network bytes."""
    s = ms // 1000
    smc = bytearray(16)
    smc[0] = 0x07
    for i in range(4):
        smc[1 + 2 * i] = (s * 37 + i * 61) & 0xFF
        smc[2 + 2 * i] = 40 + 5 * i + (s // 20) % 25
    smc[9] = 35 + s % 40
    pages = (131072, 60000 - (s % 4000) * 8, 3000)
    net = ((5_000_000_000 + ms * 1500, ms * 130), (ms * 3, ms))
    return smc, pages, net


class Console:
    """The pretend console: a hard drive, a clock, sensors, programs and a kernel."""

    def __init__(self):
        self.drive = True
        self.files = {}   # lower-case path -> bytearray
        self.dirs = set()
        self.unix_at_load = 1798318981  # 2026-12-26 21:03:01 UTC
        # (from ms, title id, kernel's name of the program, is it a game)
        self.programs = [(0, AURORA_TITLE, AURORA, False)]
        self.fail_writes = set()        # lower-case paths whose writes fail
        self.fail_thread = False
        self.smc_hang = False           # the temperature query never comes back
        self.smc_bad = False            # the SMC answers something else
        self.mm_fail = False            # MmQueryStatistics reports failure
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
        parts = path.lower().split("\\")
        for count in range(5, len(parts)):
            self.dirs.add("\\".join(parts[:count]))
        self.files[path.lower()] = bytearray(data)

    def get(self, path):
        data = self.files.get(path.lower())
        return None if data is None else bytes(data)

    def filetime(self):
        return (self.unix_at_load + self.clock_ms // 1000) * 10_000_000 + 116444736000000000

    def program(self, ms=None):
        ms = self.clock_ms if ms is None else ms
        found = self.programs[0]
        for entry in self.programs:
            if entry[0] <= ms:
                found = entry
        return found

    def image_bytes(self):
        """The 256 bytes of ExLoadedImageName right now."""
        image = self.program()[2]
        if isinstance(image, str):
            image = image.encode("latin-1") + b"\0"
        image = image[:256]
        return image + b"\xEE" * (256 - len(image))

    def ticker_path(self):
        """The one path outside its own folder the plugin may name: Aurora's ticker file."""
        image = self.image_bytes().split(b"\0")[0][:255].decode("latin-1")
        cut = image.rfind("\\")
        if not image.startswith("\\") or cut < 1:
            return None
        return (image[:cut] + TICKER_TAIL).lower()

    def _allowed(self, path):
        lower = path.lower()
        return lower == FOLDER.lower() or lower.startswith(FOLDER.lower() + "\\") or lower == self.ticker_path()

    def _path(self, emu, attributes):
        root, name, _flags = struct.unpack(">III", emu.read(attributes, 12))
        length, _maximum, buffer = struct.unpack(">HHI", emu.read(name, 8))
        if root != 0:
            self.problems.append("a file was opened relative to a handle")
        path = emu.read(buffer, length).decode("latin-1")
        if not self._allowed(path):
            self.problems.append("named a path that is neither in its folder nor Aurora's ticker file: " + path)
        return path

    def _inside(self, path):
        lower = path.lower()
        return self.drive and (lower == DEVICE or lower.startswith(DEVICE + "\\"))

    # -- imports: the thread and the clock ---------------------------------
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
        emu.set_image_name(self.image_bytes())
        return STATUS_SUCCESS

    def KeQuerySystemTime(self, emu):
        (time_at,) = emu.args(1)
        emu.write(time_at, struct.pack(">Q", self.filetime()))
        return None

    # -- imports: the sensors ------------------------------------------------
    def HalSendSMCMessage(self, emu):
        request_at, reply_at = emu.args(2)
        request = emu.read(request_at, 16)
        if request[0] != 0x07 or any(request[1:]):
            self.problems.append("sent the SMC something other than the temperature query: " + request.hex())
            return None
        if not reply_at:
            self.problems.append("sent the temperature query with nowhere for the reply")
            return None
        if self.smc_hang:
            raise PowerCut()  # the call never comes back; the console is switched off in the end
        reply = sensors(self.clock_ms)[0]
        if self.smc_bad:
            reply = bytearray(b"\x12" + bytes(reply[1:]))
        emu.write(reply_at, reply)
        return None

    def MmQueryStatistics(self, emu):
        (statistics_at,) = emu.args(1)
        (length,) = struct.unpack(">I", emu.read(statistics_at, 4))
        if length != 0x68:
            self.problems.append("MmQueryStatistics: Length is %#x, not 0x68" % length)
            return STATUS_INVALID_PARAMETER
        if self.mm_fail:
            return STATUS_INVALID_PARAMETER
        pages = sensors(self.clock_ms)[1]
        fields = [0x11110000 + index for index in range(26)]  # every other field: a value nothing should use
        fields[0] = 0x68
        fields[1] = pages[0]    # TotalPhysicalPages
        fields[3] = pages[1]    # TitleAvailablePages, offset 0x0C
        fields[14] = pages[2]   # SystemAvailablePages, offset 0x38
        emu.write(statistics_at, struct.pack(">26I", *fields))
        return STATUS_SUCCESS

    def NicGetStats(self, emu):
        mask, statistics_at = emu.args(2)
        if mask not in (1, 2):
            self.problems.append("NicGetStats: device mask %#x" % mask)
            return 0
        received, sent = sensors(self.clock_ms)[2][mask - 1]
        # Received bytes are split over the five classes of frame, as the driver keeps them.
        classes = [received // 4, received // 2, 0, received - received // 4 - received // 2, 0]
        emu.write(statistics_at, struct.pack(">Q5QI5I5I", sent, *classes, 0x77777777, *([0x66666666] * 5), 1, 2, 3, 4, 5))
        return 1

    def XamGetCurrentTitleId(self, _emu):
        return self.program()[1]

    # -- imports: files ------------------------------------------------------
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
                if lower != FOLDER.lower():
                    self.problems.append("made a folder other than its own: " + path)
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
            fresh = False
            if disposition in (FILE_OPEN, FILE_OVERWRITE) and not exists:
                return STATUS_OBJECT_NAME_NOT_FOUND
            if disposition == FILE_CREATE and exists:
                return STATUS_OBJECT_NAME_COLLISION
            if disposition in (FILE_SUPERSEDE, FILE_OVERWRITE, FILE_OVERWRITE_IF) or not exists:
                if lower in self.fail_writes:
                    return STATUS_ACCESS_DENIED
                if not exists and not lower.startswith(FOLDER.lower() + "\\"):
                    self.problems.append("made a file outside its own folder: " + path)
                self.journal.append(("create" if not exists else "truncate", path, 0, 0, self.clock_ms))
                self.files[lower] = bytearray()
                information = 2 if not exists else 3
                fresh = True
            record = {"kind": "file", "path": lower, "access": access, "fresh": fresh}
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
        fixed = FIXED_SIZES.get(record["path"], 1024)
        if offset < 0 or offset > len(data) or offset + length > fixed:
            self.problems.append("NtWriteFile: %d bytes at %d would grow %s" % (length, offset, record["path"]))
            return STATUS_NOT_IMPLEMENTED
        if not record["fresh"] and offset + length > len(data):
            self.problems.append("NtWriteFile: made %s longer in place" % record["path"])
        if length > 4096 and not record["fresh"]:
            self.problems.append("NtWriteFile: one write of %d bytes into an existing file" % length)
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
    deepest_stack = 0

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
        uc.mem_write(self.image_name_at, console.image_bytes())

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

        # Any write to mapped memory that is not the plugin's own data or stack is an error.
        # Only those areas are watched, so the plugin's ordinary writes cost nothing here.
        foreign = []
        cursor = base
        for low, high in sorted(self.writable):
            if low > cursor:
                foreign.append((cursor, low - 1))
            cursor = max(cursor, high)
        if cursor < end:
            foreign.append((cursor, end - 1))
        foreign += [(STOP_ADDRESS, STOP_ADDRESS + PAGE - 1), (KERNEL_DATA, KERNEL_DATA + PAGE - 1)]
        for low, high in foreign:
            uc.hook_add(UC_HOOK_MEM_WRITE, self._on_write, begin=low, end=high)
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

    def set_image_name(self, name):
        """The kernel changes its name of the running program; the plugin only ever reads it."""
        self.uc.mem_write(self.image_name_at, name)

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
                self.errors.append("call to an import the plugin must not have: library %d ordinal %#x" % key)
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
        if not self._own(address, size) and len(self.errors) < 20:
            self.errors.append("wrote %d bytes outside its own memory at %#x" % (size, address & MASK32))

    def _on_unmapped(self, uc, _access, address, size, _value, _user):
        self.errors.append("touched unmapped memory at %#x (%d bytes), pc %#x"
                           % (address & MASK32, size, uc.reg_read(ppc.UC_PPC_REG_PC) & MASK32))
        return False

    def _on_invalid(self, uc, _user):
        self.errors.append("invalid instruction at %#x" % (uc.reg_read(ppc.UC_PPC_REG_PC) & MASK32))
        return False

    # -- calling into the module ---------------------------------------------
    def call(self, address, arguments, stack_top, thread=False):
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
            if thread:
                # The thread runs until the pretend power cut, however many instructions that takes.
                uc.emu_start(address, STOP_ADDRESS, timeout=THREAD_TIMEOUT_US)
            else:
                uc.emu_start(address, STOP_ADDRESS, count=MAX_INSTRUCTIONS)
        except UcError as error:
            self.errors.append("the emulator stopped: %s, pc %#x" % (error, uc.reg_read(ppc.UC_PPC_REG_PC) & MASK32))
            return None
        if thread:
            # How deep the stack went: the lowest byte of it that was ever written.
            used = bytes(uc.mem_read(STACK_BASE, STACK_SIZE)).lstrip(b"\0")
            Emulator.deepest_stack = max(Emulator.deepest_stack, len(used))
            if len(used) > STACK_ALLOWED:
                self.errors.append("the thread used %d bytes of stack; it is given %d" % (len(used), THREAD_STACK))
        if self.power_cut or self.errors:
            return None
        if uc.reg_read(ppc.UC_PPC_REG_PC) & MASK32 != STOP_ADDRESS:
            self.errors.append("did not return (limit of %s reached)" % ("time" if thread else "instructions"))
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


def check_rules(console, results, what):
    """The rules that hold after any run at all."""
    results.check(not console.problems, "%s: %s" % (what, "; ".join(console.problems[:6])))
    results.check(all(entry[4] >= 30000 for entry in console.journal), "%s: touched the drive before 30 s" % what)
    for path, size in FIXED_SIZES.items():
        if path in console.files:
            results.check(len(console.files[path]) == size,
                          "%s: %s is %d bytes, not %d" % (what, path, len(console.files[path]), size))
    # While a game is on screen: small writes in place, a minute apart (start-up at 30 s aside).
    last = None
    for kind, path, _offset, length, when in console.journal:
        if when == 30000 or not console.program(when)[3]:
            continue
        results.check(kind == "write" and length <= 160 and path.lower() in (GAMES.lower(), BOOT.lower()),
                      "%s: in a game at %d ms: %s of %d bytes to %s" % (what, when, kind, length, path))
        results.check(last is None or when - last >= 60000,
                      "%s: writes in a game at %r and %d ms" % (what, last, when))
        last = when


def boot(elf, console, results, power_cut_ms=None, what="boot"):
    """Loads the module and runs its thread. Returns 'done', 'cut' or 'no thread'."""
    console.power_on()
    console.power_cut_ms = power_cut_ms
    emu = Emulator(elf, console)
    thread_entry = elf.symbols["ns_thread_entry"][0]

    result = emu.call(elf.entry, [MODULE_HANDLE, 1, 0], STACK_BASE + STACK_SIZE)
    results.check(not emu.errors, "%s: DllMain: %s" % (what, "; ".join(emu.errors[:6])))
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
        results.check(flags == 2 and system_routine == 0 and context == 0 and stack == THREAD_STACK,
                      "%s: thread made with flags %#x, stack %#x" % (what, flags, stack))
        returned = emu.call(start, [context], STACK_BASE + STACK_SIZE, thread=True)
        results.check(not emu.errors, "%s: thread: %s" % (what, "; ".join(emu.errors[:6])))
        outcome = "cut" if emu.power_cut else "done"
        results.check(emu.power_cut or returned is not None, "%s: the thread neither returned nor reached the power cut" % what)
        results.check(len(console.threads) == 1, "%s: the thread made another thread" % what)
    results.check(not console.handles, "%s: %d handles left open" % (what, len(console.handles)))
    check_rules(console, results, what)
    results.imports_used.update(console.calls)
    return outcome


# ---- what the files should hold, worked out here in Python --------------------------

def stamp(unix):
    return time.strftime("%Y-%m-%d %H:%M:%S", time.gmtime(unix))


def boot_line(fails, boots):
    return ("NSBOOT1 fails=%d boots=%06d  \r\n" % (fails, boots)).encode()


def sens_line(trying, off, ok):
    return ("NSSENS1 try=%d off=%X ok=%X      \r\n" % (trying, off, ok)).encode()


def log_line(boots, unix, image, off=0):
    text = "#%06d %sZ NS stage2 ok off=%X img=%s" % (boots, "0000-00-00 00:00:00" if unix is None else stamp(unix), off, image)
    return (text[:126].ljust(126) + "\r\n").encode("latin-1")


def blank_log():
    return (b" " * 126 + b"\r\n") * 32


def blank_games():
    return (b" " * 158 + b"\r\n") * 200


def ticks_between(first, end):
    """How many readings (one every 5 s) fall in [first, end)."""
    return 0 if end <= first else (end - first + 4999) // 5000


def expect_line(console, number, title, image, first_ms, ticks, state, working=15, clock=True):
    """The games.txt line of a session whose first reading was at first_ms and has had `ticks` readings."""
    sums, peaks = [0] * 4, [0] * 4
    mem_peak = mem_total = 0
    for k in range(ticks):
        smc, pages, _net = sensors(first_ms + k * 5000)
        for i in range(4):
            degrees = smc[2 + 2 * i] + (1 if smc[1 + 2 * i] >= 128 else 0)
            sums[i] += degrees
            peaks[i] = max(peaks[i], degrees)
        mem_peak = max(mem_peak, (pages[0] - min(pages[1], pages[0])) >> 8)
        mem_total = pages[0] >> 8
    first, last = sensors(first_ms)[2], sensors(first_ms + (ticks - 1) * 5000)[2]
    received = sent = 0
    for device in range(2):
        if working & (4 << device):
            received += (last[device][0] - first[device][0]) >> 10
            sent += (last[device][1] - first[device][1]) >> 10
    if not working & 1:
        sums, peaks = [0] * 4, [0] * 4
    if not working & 2:
        mem_peak = mem_total = 0
    name = image[8:] if image.startswith("\\Device\\") else image
    name = "".join(c if " " <= c <= "~" and c != "|" else "?" for c in name[-48:])
    temps = "|".join("%03d %03d" % ((sums[i] + ticks // 2) // ticks, peaks[i]) for i in range(4))
    text = "G1|%06d|%08X|%s|%06d|%s|%s|%04d %04d|%09d|%09d|%s" % (
        number, title, stamp(console.unix_at_load + first_ms // 1000) if clock else "0000-00-00 00:00:00",
        ticks * 5, state, temps, mem_peak, mem_total, received, sent, name)
    return (text.ljust(158) + "\r\n").encode("latin-1")


def speed(ms):
    """Network speed at the reading at `ms`, down and up, in tenths of a kB per second."""
    now, before = sensors(ms)[2], sensors(ms - 5000)[2]
    return [sum(now[device][way] - before[device][way] for device in range(2)) // 512 for way in range(2)]


def speed_line(ms):
    down, up = speed(ms)
    return "speed down=%06d.%d up=%06d.%d kB/s" % (down // 10, down % 10, up // 10, up % 10)


def games_line(console, slot):
    data = console.get(GAMES) or b""
    return data[slot * 160:slot * 160 + 160]


def now_lines(console):
    data = console.get(NOW) or b""
    return [data[i:i + 80].decode("latin-1").rstrip() for i in range(0, len(data), 80)]


def ticker_tail(data):
    return data[:-2].rstrip(b" ")[-37:]


# ---- scenarios ---------------------------------------------------------------------

def scenario_first_boot(elf, r):
    con = Console()
    r.check(boot(elf, con, r, power_cut_ms=600000) == "cut", "first boot: did not run until the power cut")
    r.check(con.get(BOOT) == boot_line(0, 1), "first boot: boot.txt is %r" % con.get(BOOT))
    r.check(con.get(SENS) == sens_line(0, 0, 15), "first boot: sens.txt is %r" % con.get(SENS))
    want = bytearray(blank_log())
    want[128:256] = log_line(1, con.unix_at_load + 30, AURORA)
    r.check(con.get(LOG) == bytes(want), "first boot: log.txt is not one line in slot 1: %r" % (con.get(LOG) or b"")[128:256])
    r.check(con.get(GAMES) == blank_games(), "first boot: games.txt is not 200 blank lines")
    r.check(sorted(con.files) == sorted(p.lower() for p in (BOOT, SENS, LOG, GAMES, NOW)),
            "first boot: files are %r" % sorted(con.files))

    # now.txt was last written at 585 s, the last reading that is a multiple of 15 s.
    smc, pages, net = sensors(585000)
    want_now = [
        "NSNOW1 #000001 %sZ up=585 s" % stamp(con.unix_at_load + 585),
        "title=FFFF0055 home=1 aurora=1 ticker=0",
        "img=" + AURORA,
        "temp cpu=%03d.%d gpu=%03d.%d ram=%03d.%d case=%03d.%d fan=%03d" % (
            smc[2], smc[1] * 10 // 256, smc[4], smc[3] * 10 // 256, smc[6], smc[5] * 10 // 256,
            smc[8], smc[7] * 10 // 256, smc[9]),
        "smc=" + " ".join("%02X" % b for b in smc),
        "mem used=%04d total=0512 MB pages=%08X,%08X,%08X" % ((pages[0] - pages[1]) >> 8, pages[0], pages[1], pages[2]),
        "net wired rx=%09d tx=%09d kB wifi rx=%09d tx=%09d kB" % (
            net[0][0] >> 10, net[0][1] >> 10, net[1][0] >> 10, net[1][1] >> 10),
        "sensors off=0 games=1 next=000001",
        speed_line(585000),
    ]
    got_now = now_lines(con)
    for index, line in enumerate(want_now):
        r.check(index < len(got_now) and got_now[index] == line,
                "first boot: now.txt line %d is %r, expected %r" % (index, got_now[index:index + 1], line))

    start = [(e[0], e[1].lower(), e[2], e[3]) for e in con.journal if e[4] == 30000]
    r.check(start == [
        ("mkdir", FOLDER.lower(), 0, 0),
        ("create", BOOT.lower(), 0, 0), ("write", BOOT.lower(), 0, 32),
        ("create", SENS.lower(), 0, 0)] + [("write", SENS.lower(), 0, 32)] * 5 + [
        ("create", LOG.lower(), 0, 0), ("write", LOG.lower(), 0, 4096),
        ("create", GAMES.lower(), 0, 0), ("write", GAMES.lower(), 0, 32000)],
        "first boot: drive activity at 30 s was %r" % start)
    later = [(e[0], e[1].lower(), e[2], e[3], e[4]) for e in con.journal if e[4] > 30000]
    want_later = [("create", NOW.lower(), 0, 0, 35000), ("write", NOW.lower(), 0, 720, 35000)]
    for when in range(45000, 600000, 15000):
        want_later.append(("write", NOW.lower(), 0, 720, when))
        if when == 120000:
            want_later.insert(len(want_later) - 1, ("write", BOOT.lower(), 0, 32, 120000))
    r.check(later == want_later, "first boot: drive activity after 30 s was not now.txt every 15 s: %r" % later[:8])
    r.check(con.calls.count("HalSendSMCMessage") == 114, "first boot: %d temperature queries, expected 114"
            % con.calls.count("HalSendSMCMessage"))

    # A second start tries no sensor again and makes no file.
    r.check(boot(elf, con, r, power_cut_ms=200000, what="second boot") == "cut", "second boot: did not run")
    r.check(con.get(BOOT) == boot_line(0, 2), "second boot: boot.txt is %r" % con.get(BOOT))
    r.check(not [e for e in con.journal if e[1].lower() in (SENS.lower(), GAMES.lower())],
            "second boot: wrote sens.txt or games.txt again")
    r.check((con.get(LOG) or b"")[256:384] == log_line(2, con.unix_at_load + 30, AURORA), "second boot: log line")


def scenario_game_and_back(elf, r):
    con = Console()
    con.put(AURORA_TICKER, b"old")
    end = 200000 + 45 * 60000
    con.programs = [(0, AURORA_TITLE, AURORA, False), (200000, HALO_TITLE, HALO, True), (end, AURORA_TITLE, AURORA, False)]

    # Power lost 20 minutes into the game: the line is at most a minute old and marked R.
    r.check(boot(elf, con, r, power_cut_ms=200000 + 20 * 60000 + 7000, what="cut in game") == "cut", "cut in game")
    want_cut = expect_line(con, 1, HALO_TITLE, HALO, 200000, 240, "R")
    r.check(games_line(con, 1) == want_cut, "cut in game: line is %r, expected %r" % (games_line(con, 1), want_cut))
    r.check([e[0] for e in con.journal if e[1].lower() == AURORA_TICKER.lower()].count("truncate") == 1,
            "the ticker file was not replaced exactly once")
    r.check(not [e for e in con.journal if e[1].lower() == AURORA_TICKER.lower() and e[0] == "create"],
            "the ticker file was created")

    # The whole evening.
    r.check(boot(elf, con, r, power_cut_ms=end + 300000, what="evening") == "cut", "evening: did not run")
    r.check(games_line(con, 1) == want_cut, "evening: the interrupted session's line changed")
    want = expect_line(con, 2, HALO_TITLE, HALO, 200000, 540, "E")
    r.check(games_line(con, 2) == want, "evening: line is %r, expected %r" % (games_line(con, 2), want))
    games = con.get(GAMES)
    r.check(games[:160] + games[480:] == blank_games()[:160] + blank_games()[480:], "evening: other lines changed")
    in_game = [(e[0], e[1].lower(), e[2], e[3]) for e in con.journal if con.program(e[4])[3]]
    r.check(in_game == [("write", GAMES.lower(), 320, 160)] * 45,
            "evening: in the game the drive saw %d writes: %r" % (len(in_game), in_game[:4]))
    ticker = con.get(AURORA_TICKER)
    r.check(len(ticker) == 1024, "evening: the ticker file is %d bytes" % len(ticker))
    r.check(ticker.startswith(
        b'<?xml version="1.0" encoding="UTF-8"?>\r\n<rss version="2.0"><channel><title>Xbox stats</title>'
        b"<link>http://127.0.0.1/</link><description>NIGHTSILK-OK</description><item><title>Now: CPU "),
        "evening: the ticker file starts %r" % ticker[:200])
    peaks = [max(sensors(200000 + k * 5000)[0][2 + 2 * i] + (sensors(200000 + k * 5000)[0][1 + 2 * i] >= 128)
                 for k in range(540)) for i in range(2)]
    item = "<item><title>Last game 4D5307E6: 0 h 45 min, peak CPU %d C, GPU %d C</title>" % (peaks[0], peaks[1])
    r.check(item.encode() in ticker, "evening: the ticker file lacks %r: %r" % (item, ticker[400:900]))
    last = end + 295000  # the last reading before the power cut; it is a multiple of 15 s
    down, up = speed(last)
    net = sensors(last)[2]
    item = "<item><title>Network: %d.%d kB/s down, %d.%d kB/s up, since power on %d MB down, %d MB up</title>" % (
        down // 10, down % 10, up // 10, up % 10,
        (net[0][0] >> 20) + (net[1][0] >> 20), (net[0][1] >> 20) + (net[1][1] >> 20))
    r.check(item.encode() in ticker, "evening: the ticker file lacks %r: %r" % (item, ticker[380:700]))
    r.check(ticker_tail(ticker) == b"</description></item></channel></rss>" and ticker.endswith(b"\r\n"),
            "evening: the ticker file ends %r" % ticker[-80:])
    r.check(all(c in (13, 10) or (32 <= c <= 126 and c != 38) for c in ticker), "evening: odd bytes in the ticker file")
    ticker_writes = [(e[0], e[2], e[3]) for e in con.journal if e[1].lower() == AURORA_TICKER.lower()]
    r.check(ticker_writes and all(w == ("write", 0, 1024) for w in ticker_writes),
            "evening: the ticker file was not rewritten in place: %r" % ticker_writes[:4])

    r.check(boot(elf, con, r, power_cut_ms=60000, what="next day") == "cut", "next day: did not run")
    r.check(now_lines(con)[7:] == ["sensors off=0 games=1 next=000003", speed_line(45000)], "next day: %r" % now_lines(con)[7:])
    r.check(b"<item><title>Last game 4D5307E6: 0 h 45 min" in con.get(AURORA_TICKER), "next day: last game forgotten")


def scenario_back_to_back(elf, r):
    con = Console()
    disc = "\\Device\\Cdrom0\\de|fault\x01.xex"
    con.programs = [
        (0, 0xFFFE07D1, "\\Device\\Flash\\dash.xex", False),                               # the official dashboard
        (60000, 0x11111111, HALO, True),                                                      # 55 s: no line
        (115000, AURORA_TITLE, "\\Device\\Harddisk0\\Partition1\\Aurora\\AURORA.XEX", False),
        (200000, 0x22222222, HALO, True),                                                     # 100 s
        (300000, 0x33333333, "\\Device\\Harddisk0\\Partition1\\Games\\Other\\game.xex", True),  # 40 s: no line
        (340000, 0x44444444, disc, True),                                                     # to the end
    ]
    r.check(boot(elf, con, r, power_cut_ms=940000) == "cut", "back to back: did not run")
    want = expect_line(con, 1, 0x22222222, HALO, 200000, 20, "E")
    r.check(games_line(con, 1) == want, "back to back: line 1 is %r, expected %r" % (games_line(con, 1), want))
    want = expect_line(con, 2, 0x44444444, disc, 340000, 120, "R")
    r.check(games_line(con, 2) == want, "back to back: line 2 is %r, expected %r" % (games_line(con, 2), want))
    games = con.get(GAMES)
    r.check(games[:160] + games[480:] == blank_games()[:160] + blank_games()[480:], "back to back: other lines changed")
    r.check(now_lines(con)[1:2] == ["title=FFFF0055 home=1 aurora=1 ticker=0"], "back to back: %r" % now_lines(con)[1:2])


def scenario_guards(elf, r):
    con = Console()
    con.drive = False
    r.check(boot(elf, con, r, power_cut_ms=600000, what="missing drive") == "done", "missing drive: kept running")
    r.check(not con.files and not con.dirs and not con.journal, "missing drive: something was written")
    r.check(con.clock_ms == 30000, "missing drive: kept waiting after giving up")
    r.check(con.calls.count("NtCreateFile") == 1, "missing drive: tried the drive more than once")
    r.check("HalSendSMCMessage" not in con.calls and "NicGetStats" not in con.calls, "missing drive: read sensors")

    con = Console()
    con.put(OFF, b"")
    con.put(BOOT, boot_line(1, 41))
    r.check(boot(elf, con, r, power_cut_ms=600000, what="off.txt") == "done", "off.txt: kept running")
    r.check(not con.journal and con.get(BOOT) == boot_line(1, 41) and con.get(LOG) is None, "off.txt: something was written")
    r.check("HalSendSMCMessage" not in con.calls, "off.txt: read sensors")
    del con.files[OFF.lower()]
    r.check(boot(elf, con, r, power_cut_ms=200000, what="off.txt removed") == "cut" and con.get(BOOT) == boot_line(0, 42),
            "off.txt removed: did not run")

    con = Console()
    r.check(boot(elf, con, r, power_cut_ms=60000) == "cut" and con.get(BOOT) == boot_line(1, 1), "failed start 1")
    r.check(boot(elf, con, r, power_cut_ms=119000) == "cut" and con.get(BOOT) == boot_line(2, 2), "failed start 2")
    files_before = {path: bytes(data) for path, data in con.files.items()}
    for attempt in range(3):
        r.check(boot(elf, con, r, power_cut_ms=600000, what="guarded start") == "done", "guarded start: kept running")
        r.check(not con.journal and con.clock_ms == 30000, "guarded start %d: did something" % attempt)
        r.check("HalSendSMCMessage" not in con.calls and "MmQueryStatistics" not in con.calls and
                "NicGetStats" not in con.calls and "XamGetCurrentTitleId" not in con.calls,
                "guarded start %d: read sensors" % attempt)
        r.check({path: bytes(data) for path, data in con.files.items()} == files_before, "guarded start: files changed")
    del con.files[BOOT.lower()]
    r.check(boot(elf, con, r, power_cut_ms=300000) == "cut" and con.get(BOOT) == boot_line(0, 1), "boot.txt deleted: did not run again")
    r.check(boot(elf, con, r, power_cut_ms=10000) == "cut" and not con.journal and con.calls == ["ExCreateThread", "NtClose", "KeDelayExecutionThread"],
            "power lost in the first 30 s: something was done: %r" % con.calls)

    con = Console()
    con.fail_writes.add(BOOT.lower())
    r.check(boot(elf, con, r, power_cut_ms=600000, what="boot.txt cannot be written") == "done", "unwritable boot.txt: kept running")
    r.check(not con.files and con.clock_ms == 30000 and "HalSendSMCMessage" not in con.calls, "unwritable boot.txt: carried on")

    con = Console()
    con.fail_thread = True
    r.check(boot(elf, con, r, what="no thread") == "no thread", "failed ExCreateThread: a thread ran")
    r.check(not con.journal and not con.files, "failed ExCreateThread: something was written")

    # Started straight into a game: the count is still cleared, as that minute's one write.
    con = Console()
    con.programs = [(0, HALO_TITLE, HALO, True)]
    r.check(boot(elf, con, r, power_cut_ms=151000, what="boot into a game") == "cut" and con.get(BOOT) == boot_line(0, 1),
            "boot into a game: boot.txt is %r" % con.get(BOOT))


def scenario_sensor_never_answers(elf, r):
    con = Console()
    con.smc_hang = True
    r.check(boot(elf, con, r, power_cut_ms=600000, what="query never answered") == "cut" and con.clock_ms == 30000,
            "query never answered: carried on")
    r.check(con.get(SENS) == sens_line(1, 0, 0), "query never answered: sens.txt is %r" % con.get(SENS))
    r.check(con.get(BOOT) == boot_line(1, 1), "query never answered: boot.txt is %r" % con.get(BOOT))
    r.check(con.calls.count("HalSendSMCMessage") == 1, "query never answered: asked more than once")

    r.check(boot(elf, con, r, power_cut_ms=600000, what="after that") == "cut" and con.clock_ms == 600000, "after that: did not run")
    r.check("HalSendSMCMessage" not in con.calls, "after that: sent the query again")
    r.check(con.calls.count("MmQueryStatistics") > 100 and con.calls.count("NicGetStats") > 200, "after that: other sensors unused")
    r.check(con.get(SENS) == sens_line(0, 1, 14), "after that: sens.txt is %r" % con.get(SENS))
    r.check(con.get(BOOT) == boot_line(0, 2), "after that: boot.txt is %r" % con.get(BOOT))
    r.check((con.get(LOG) or b"")[256:384] == log_line(2, con.unix_at_load + 30, AURORA, off=1), "after that: log line")
    lines = now_lines(con)
    r.check(lines[3:5] == ["temp none", "smc=none"] and lines[5].startswith("mem used=") and
            lines[7] == "sensors off=1 games=1 next=000001", "after that: now.txt is %r" % lines)
    r.check(boot(elf, con, r, power_cut_ms=100000, what="third") == "cut" and "HalSendSMCMessage" not in con.calls and
            not [e for e in con.journal if e[1].lower() == SENS.lower()], "third start: touched the sensor or sens.txt")


def scenario_failed_sensors(elf, r):
    con = Console()
    con.smc_bad = True
    con.mm_fail = True
    con.programs = [(0, AURORA_TITLE, AURORA, False), (40000, HALO_TITLE, HALO, True), (640000, AURORA_TITLE, AURORA, False)]
    r.check(boot(elf, con, r, power_cut_ms=700000) == "cut", "failed sensors: did not run")
    want = expect_line(con, 1, HALO_TITLE, HALO, 40000, 120, "E", working=12)
    r.check(games_line(con, 1) == want, "failed sensors: line is %r, expected %r" % (games_line(con, 1), want))
    lines = now_lines(con)
    r.check(lines[3:6] == ["temp none", "smc=none", "mem none"], "failed sensors: now.txt is %r" % lines[3:6])
    r.check(con.get(SENS) == sens_line(0, 0, 15), "failed sensors: a sensor that answered was switched off")

    for path in (LOG, GAMES, NOW):
        con = Console()
        con.programs = [(0, AURORA_TITLE, AURORA, False), (40000, HALO_TITLE, HALO, True), (640000, AURORA_TITLE, AURORA, False)]
        con.fail_writes = {path.lower()}
        r.check(boot(elf, con, r, power_cut_ms=700000, what="unwritable " + path) == "cut", "unwritable file: stopped")
        r.check(con.get(path) is None and con.get(BOOT) == boot_line(0, 1), "unwritable %s: exists, or the start was not counted good" % path)


def scenario_damaged_files(elf, r):
    rubbish = bytes((i * 131 + 17) & 0xFF for i in range(40000))
    programs = [(0, AURORA_TITLE, AURORA, False), (40000, HALO_TITLE, HALO, True), (160000, AURORA_TITLE, AURORA, False)]
    for size in (0, 1, 160, 31999, 32001):
        con = Console()
        con.programs = programs
        con.put(GAMES, rubbish[:size])
        con.put(NOW, rubbish[:size % 2000])
        con.put(SENS, rubbish[:size % 77])
        con.put(BOOT, rubbish[:size % 50])
        con.put(AURORA_TICKER, rubbish[:5000])
        r.check(boot(elf, con, r, power_cut_ms=300000, what="damaged files") == "cut", "damaged files: did not run")
        want = bytearray(blank_games())
        want[160:320] = expect_line(con, 1, HALO_TITLE, HALO, 40000, 24, "E")
        r.check(con.get(GAMES) == bytes(want), "games.txt of %d bytes was not replaced: %r" % (size, games_line(con, 1)))
        r.check(con.get(SENS) == sens_line(0, 0, 15) and con.get(BOOT) == boot_line(0, 1), "damaged sens.txt or boot.txt")
        ticker = con.get(AURORA_TICKER)
        r.check(len(ticker) == 1024 and b"NIGHTSILK-OK" in ticker and ticker_tail(ticker) == b"</description></item></channel></rss>",
                "damaged ticker file was not replaced")
        r.check(len(now_lines(con)) == 9 and now_lines(con)[0].startswith("NSNOW1 #000001 "), "damaged now.txt")
    con = Console()
    con.programs = programs
    con.put(GAMES, rubbish[:32000])
    boot(elf, con, r, power_cut_ms=300000, what="rubbish games.txt")
    want = bytearray(rubbish[:32000])
    want[160:320] = expect_line(con, 1, HALO_TITLE, HALO, 40000, 24, "E")
    r.check(con.get(GAMES) == bytes(want), "rubbish games.txt of the right size: more than one line changed")

    # Old sessions are found again: the highest number in its own line decides the next one.
    con = Console()
    con.programs = programs
    old = bytearray(blank_games())
    old[37 * 160:38 * 160] = expect_line(con, 37, 0xAAAAAAAA, HALO, 40000, 24, "E")
    old[5 * 160:6 * 160] = expect_line(con, 999, 0xBBBBBBBB, HALO, 40000, 24, "E")  # 999 does not belong in line 5
    con.put(GAMES, bytes(old))
    boot(elf, con, r, power_cut_ms=300000, what="old sessions")
    want = bytearray(old)
    want[38 * 160:39 * 160] = expect_line(con, 38, HALO_TITLE, HALO, 40000, 24, "E")
    r.check(con.get(GAMES) == bytes(want), "old sessions: line 38 is %r" % games_line(con, 38))


def scenario_odd_names_and_clocks(elf, r):
    con = Console()
    con.programs = [(0, 0x12345678, b"A" * 256, True)]  # no terminator: reading byte 257 would leave the kernel's page
    r.check(boot(elf, con, r, power_cut_ms=200000, what="unterminated name") == "cut", "unterminated name: did not run")
    want = expect_line(con, 1, 0x12345678, "A" * 255, 35000, 12, "R")
    r.check(games_line(con, 1) == want, "unterminated name: line is %r, expected %r" % (games_line(con, 1), want))
    r.check((con.get(LOG) or b"")[128:256] == log_line(1, con.unix_at_load + 30, "A" * 255), "unterminated name: log line")

    for unix in (-11644473600 + 5, 0x1_0000_0000):  # the year 1601, and past 2106
        con = Console()
        con.unix_at_load = unix
        con.programs = [(0, AURORA_TITLE, AURORA, False), (40000, HALO_TITLE, HALO, True)]
        r.check(boot(elf, con, r, power_cut_ms=200000, what="odd clock") == "cut", "odd clock: did not run")
        r.check((con.get(LOG) or b"")[128:256] == log_line(1, None, AURORA), "odd clock: log line")
        want = expect_line(con, 1, HALO_TITLE, HALO, 40000, 12, "R", clock=False)
        r.check(games_line(con, 1) == want, "odd clock: line is %r, expected %r" % (games_line(con, 1), want))


def scenario_unload(elf, r):
    con = Console()
    con.power_on()
    emu = Emulator(elf, con)
    result = emu.call(elf.entry, [MODULE_HANDLE, 0, 0], STACK_BASE + STACK_SIZE)
    r.check(result == 1 and not emu.errors and not con.calls, "DLL_PROCESS_DETACH: did something (%r)" % con.calls)


SCENARIOS = [
    ("first boot, Aurora only", scenario_first_boot),
    ("a game and back to Aurora", scenario_game_and_back),
    ("games back to back", scenario_back_to_back),
    ("missing drive, off.txt, boot guard", scenario_guards),
    ("temperature query never answered", scenario_sensor_never_answers),
    ("failed sensors and writes", scenario_failed_sensors),
    ("damaged files", scenario_damaged_files),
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
        began = time.time()
        try:
            scenario(elf, results)
        except Exception:
            results.failures.append("the test itself broke:\n" + traceback.format_exc())
        used |= results.imports_used
        print("%s  %-36s %5d checks  %5.1f s" % ("FAIL" if results.failures else "PASS", name, results.checks,
                                                 time.time() - began))
        for failure in results.failures[:12]:
            print("      " + failure)
        failed += bool(results.failures)
    print("CPU: " + str(Emulator.mode_note))
    print("deepest stack use by the thread: %d bytes of %d" % (Emulator.deepest_stack, THREAD_STACK))
    unused = sorted(set(EXPECTED_FUNCTIONS.values()) - used)
    print("imports called: " + ", ".join(sorted(used)))
    if unused:
        print("FAIL  imports never called by any scenario: " + ", ".join(unused))
        failed += 1
    print("emulation: %d of %d scenarios passed" % (len(SCENARIOS) - failed, len(SCENARIOS)))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
