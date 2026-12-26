/*
 * Nightsilk Stats - the Xbox 360 side: DllMain, the thread, and the
 * functions of ns_platform.h made from kernel calls.
 *
 * The module is a title DLL that the PeerPressure softmod loads into one
 * game ("DLL sideloading"): it is loaded after the game's own file and
 * before the game starts, and the console unloads it when the game ends.
 * So its thread is a title thread, the kind a game makes for itself: the
 * console stops title threads when the game ends, before it unloads the
 * game's modules. A system thread would carry on in code that is gone.
 *
 * Every call here is declared in the Xenon Forge headers
 * (src/sdk/include/xbox360, commit 336116a5). The imports, from
 * xboxkrnl.exe unless marked:
 *
 *   0x00D ExCreateThread              0x0DB NtFlushBuffersFile
 *   0x05A KeDelayExecutionThread      0x0E7 NtQueryFullAttributesFile
 *   0x084 KeQuerySystemTime           0x0F0 NtReadFile
 *   0x0CF NtClose                     0x0FF NtWriteFile
 *   0x0D2 NtCreateFile                0x1AF ExLoadedImageName (variable)
 *   stage 2 only:
 *   0x029 HalSendSMCMessage           0x209 NicGetStats
 *   0x0C6 MmQueryStatistics           0x1CF XamGetCurrentTitleId (xam.xex)
 *
 * Read-only toward the system and the game: nothing is hooked or patched,
 * and the only memory written is this module's own data and its thread's
 * stack.
 */
#ifndef NS_STAGE
#error "build with -DNS_STAGE=1 (start, wait, one log line) or -DNS_STAGE=2 (sensors and files)"
#endif

#include <xbox360/xboxkrnl.h>
#include <xbox360/xam.h>

#include "ns_core.h"
#include "ns_platform.h"
#include "ns_stage2.h"

/* Values the headers leave out. */
#define NS_FILE_LIST_DIRECTORY 0x0001u       /* same bit as FILE_READ_ACCESS */
#define NS_STATUS_END_OF_FILE ((NTSTATUS)0xC0000011)

/* The thread's stack. File calls run on it. */
#define NS_STACK_SIZE 0x10000u

/*
 * ExCreateThread's flags. None: a title thread that starts at once, as
 * Xenon Forge's own titles make theirs. Never EX_CREATE_FLAG_SYSTEM: a
 * system thread is not stopped when the game ends.
 */
#define NS_THREAD_FLAGS 0u

/* ns_entry.S: saves the registers the kernel expects back, then calls ns_thread_main. */
extern VOID ns_thread_entry(PVOID StartContext);
VOID ns_thread_main(PVOID StartContext);

/* ---- small helpers -------------------------------------------------------- */

static NTSTATUS ns_open(
    HANDLE *handle,
    const char *path,
    ACCESS_MASK access,
    ULONG attributes,
    ULONG share,
    ULONG disposition,
    ULONG options) {
    STRING name;
    OBJECT_ATTRIBUTES object;
    IO_STATUS_BLOCK io;
    USHORT length = 0;

    while (path[length] != 0) {
        length++;
    }
    name.Length = length;
    name.MaximumLength = (USHORT)(length + 1u);
    name.Buffer = (PCHAR)path;
    object.RootDirectory = NULL;
    object.ObjectName = &name;
    object.Attributes = OBJ_CASE_INSENSITIVE;
    io.Status = 0;
    io.Information = 0;
    *handle = NULL;
    return NtCreateFile(
        handle,
        access | SYNCHRONIZE,
        &object,
        &io,
        NULL,
        attributes,
        share,
        disposition,
        options | FILE_SYNCHRONOUS_IO_NONALERT);
}

static int ns_write(const char *path, ULONG disposition, ULONG offset, const void *buffer, ULONG length) {
    HANDLE file;
    IO_STATUS_BLOCK io;
    LARGE_INTEGER position;
    NTSTATUS status;
    int failed;

    status = ns_open(
        &file,
        path,
        GENERIC_WRITE,
        FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ,
        disposition,
        FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(status)) {
        return 1;
    }
    position.HighPart = 0;
    position.LowPart = offset;
    io.Status = 0;
    io.Information = 0;
    status = NtWriteFile(file, NULL, NULL, NULL, &io, (PVOID)buffer, length, &position);
    failed = !NT_SUCCESS(status) || io.Information != length;
    if (!failed) {
        /* Ask for the bytes to reach the disk before the handle goes. */
        io.Status = 0;
        io.Information = 0;
        (void)NtFlushBuffersFile(file, &io);
    }
    (void)NtClose(file);
    return failed;
}

/* ---- ns_platform.h ---------------------------------------------------------- */

int ns_plat_sleep_ms(ns_u32 milliseconds) {
    /* A negative interval is relative, in 100 ns units. At most 60 s a call. */
    while (milliseconds != 0u) {
        ULONG step = milliseconds > 60000u ? 60000u : milliseconds;
        LARGE_INTEGER interval;

        interval.HighPart = -1;
        interval.LowPart = 0u - step * 10000u;
        (void)KeDelayExecutionThread(KernelMode, FALSE, &interval);
        milliseconds -= step;
    }
    return 0;
}

int ns_plat_time(ns_u32 *high, ns_u32 *low) {
    LARGE_INTEGER now;

    now.HighPart = 0;
    now.LowPart = 0;
    KeQuerySystemTime(&now);
    *high = (ns_u32)now.HighPart;
    *low = (ns_u32)now.LowPart;
    return 0;
}

int ns_plat_dir_ensure(const char *path) {
    HANDLE directory;
    NTSTATUS status = ns_open(
        &directory,
        path,
        NS_FILE_LIST_DIRECTORY,
        FILE_ATTRIBUTE_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        FILE_OPEN_IF,
        FILE_DIRECTORY_FILE);

    if (!NT_SUCCESS(status)) {
        return 1;
    }
    (void)NtClose(directory);
    return 0;
}

int ns_plat_size(const char *path, ns_u32 *size) {
    STRING name;
    OBJECT_ATTRIBUTES object;
    FILE_NETWORK_OPEN_INFORMATION information;
    USHORT length = 0;

    while (path[length] != 0) {
        length++;
    }
    name.Length = length;
    name.MaximumLength = (USHORT)(length + 1u);
    name.Buffer = (PCHAR)path;
    object.RootDirectory = NULL;
    object.ObjectName = &name;
    object.Attributes = OBJ_CASE_INSENSITIVE;
    information.EndOfFile.HighPart = 0;
    information.EndOfFile.LowPart = 0;
    information.FileAttributes = 0;
    if (!NT_SUCCESS(NtQueryFullAttributesFile(&object, &information))) {
        return 1;
    }
    if ((information.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0u) {
        return 1;
    }
    *size = information.EndOfFile.HighPart != 0 ? 0xFFFFFFFFu : (ns_u32)information.EndOfFile.LowPart;
    return 0;
}

int ns_plat_read(const char *path, void *buffer, ns_u32 capacity, ns_u32 *got) {
    HANDLE file;
    IO_STATUS_BLOCK io;
    LARGE_INTEGER position;
    NTSTATUS status;

    status = ns_open(
        &file,
        path,
        GENERIC_READ,
        FILE_ATTRIBUTE_NORMAL,
        FILE_SHARE_READ,
        FILE_OPEN,
        FILE_NON_DIRECTORY_FILE);
    if (!NT_SUCCESS(status)) {
        return 1;
    }
    position.HighPart = 0;
    position.LowPart = 0;
    io.Status = 0;
    io.Information = 0;
    status = NtReadFile(file, NULL, NULL, NULL, &io, buffer, capacity, &position);
    (void)NtClose(file);
    if (status == NS_STATUS_END_OF_FILE) {
        *got = 0;
        return 0;
    }
    if (!NT_SUCCESS(status) || io.Information > capacity) {
        return 1;
    }
    *got = (ns_u32)io.Information;
    return 0;
}

int ns_plat_write_all(const char *path, const void *buffer, ns_u32 length) {
    return ns_write(path, FILE_OVERWRITE_IF, 0, buffer, length);
}

int ns_plat_write_at(const char *path, ns_u32 offset, const void *buffer, ns_u32 length) {
    return ns_write(path, FILE_OPEN, offset, buffer, length);
}

int ns_plat_image_name(char *buffer, ns_u32 capacity) {
    /* The kernel's own 256-byte name of the running program. Read only. */
    const char *name = ExLoadedImageName;
    ns_u32 index = 0;

    if (capacity == 0u) {
        return 1;
    }
    while (index + 1u < capacity && index < EX_LOADED_IMAGE_NAME_SIZE - 1u && name[index] != 0) {
        buffer[index] = name[index];
        index++;
    }
    buffer[index] = 0;
    return 0;
}

#if NS_STAGE >= 2

/* ---- ns_platform.h, stage 2 ------------------------------------------------------ */

int ns_plat_write_existing(const char *path, const void *buffer, ns_u32 length) {
    /* FILE_OVERWRITE empties a file that exists and fails if there is none. */
    return ns_write(path, FILE_OVERWRITE, 0, buffer, length);
}

int ns_plat_temps(ns_u8 reply[16]) {
    SMC_MESSAGE request;
    SMC_MESSAGE answer;
    ns_u32 index;

    request.Command = 0;
    answer.Command = 0;
    for (index = 0; index < SMC_MESSAGE_LENGTH - 1u; index++) {
        request.Data[index] = 0;
        answer.Data[index] = 0;
    }
    /*
     * The one query this plugin ever sends. The SMC answers it on every
     * console; a query it does not know would never be answered.
     */
    request.Command = SMC_COMMAND_QUERY_TEMPERATURES;
    HalSendSMCMessage(&request, &answer);
    if (answer.Command != SMC_COMMAND_QUERY_TEMPERATURES) {
        return 1;
    }
    reply[0] = answer.Command;
    for (index = 0; index < SMC_MESSAGE_LENGTH - 1u; index++) {
        reply[index + 1u] = answer.Data[index];
    }
    return 0;
}

int ns_plat_memory(ns_u32 *total, ns_u32 *title_free, ns_u32 *system_free) {
    MM_STATISTICS statistics;
    ns_u8 *bytes = (ns_u8 *)&statistics;
    ns_u32 index;

    for (index = 0; index < (ns_u32)sizeof(statistics); index++) {
        bytes[index] = 0;
    }
    statistics.Length = (ULONG)sizeof(statistics);
    if (!NT_SUCCESS(MmQueryStatistics(&statistics))) {
        return 1;
    }
    *total = (ns_u32)statistics.TotalPhysicalPages;
    *title_free = (ns_u32)statistics.TitleAvailablePages;
    *system_free = (ns_u32)statistics.SystemAvailablePages;
    return 0;
}

int ns_plat_net(ns_u32 device, ns_u32 received[2], ns_u32 sent[2]) {
    NIC_STATS statistics;
    ns_u8 *bytes = (ns_u8 *)&statistics;
    ULONGLONG total = 0;
    ns_u32 index;

    for (index = 0; index < (ns_u32)sizeof(statistics); index++) {
        bytes[index] = 0;
    }
    /* What the function returns is not stated in the headers, so it is not used. */
    (void)NicGetStats(device == 1u ? NIC_DEVICE_EMAC : NIC_DEVICE_WIRELESS, &statistics);
    for (index = 0; index < (ns_u32)NicFrameClassCount; index++) {
        total += statistics.RecvBytes[index];
    }
    received[0] = (ns_u32)(total >> 32);
    received[1] = (ns_u32)total;
    sent[0] = (ns_u32)(statistics.XmitBytes >> 32);
    sent[1] = (ns_u32)statistics.XmitBytes;
    return 0;
}

int ns_plat_title(ns_u32 *title) {
    *title = (ns_u32)XamGetCurrentTitleId();
    return 0;
}

#endif /* NS_STAGE >= 2 */

/* ---- the module ----------------------------------------------------------------- */

VOID ns_thread_main(PVOID StartContext) {
    (void)StartContext;
#if NS_STAGE >= 2
    (void)ns_run_stage2();
#else
    (void)ns_run_stage1();
#endif
    /*
     * Reached when stage 1 has finished, or when the start-up checks said
     * stop. Returning ends the thread; the module stays loaded and does
     * nothing more until the console unloads it with the game.
     */
}

BOOL DllMain(HANDLE Module, DWORD Reason, PVOID Reserved) {
    (void)Module;
    (void)Reserved;
    if (Reason == DLL_PROCESS_ATTACH) {
        HANDLE thread = NULL;
        NTSTATUS status = ExCreateThread(
            &thread,
            NS_STACK_SIZE,
            NULL,
            NULL,
            ns_thread_entry,
            NULL,
            NS_THREAD_FLAGS);

        if (NT_SUCCESS(status) && thread != NULL) {
            (void)NtClose(thread);
        }
    }
    /*
     * DLL_PROCESS_DETACH: nothing to do. The module holds nothing open
     * between calls, and its thread is the console's to stop.
     *
     * Always TRUE: a failed start must never look like a failed load.
     */
    return TRUE;
}
