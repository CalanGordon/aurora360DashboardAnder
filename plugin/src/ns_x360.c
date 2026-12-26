/*
 * Nightsilk Stats - the Xbox 360 side: DllMain, the thread, and the
 * functions of ns_platform.h made from kernel calls.
 *
 * Every kernel call here is declared in the Xenon Forge headers
 * (src/sdk/include/xbox360, commit 336116a5). Imports of stage 1, all from
 * xboxkrnl.exe:
 *
 *   0x00D ExCreateThread              0x0DB NtFlushBuffersFile
 *   0x05A KeDelayExecutionThread      0x0E7 NtQueryFullAttributesFile
 *   0x084 KeQuerySystemTime           0x0F0 NtReadFile
 *   0x0CF NtClose                     0x0FF NtWriteFile
 *   0x0D2 NtCreateFile                0x1AF ExLoadedImageName (variable)
 *
 * Read-only toward the system: nothing is hooked or patched, and the only
 * memory written is this module's own data and its thread's stack.
 */
#include <xbox360/xboxkrnl.h>

#include "ns_core.h"
#include "ns_platform.h"

/* Values the headers leave out. */
#define NS_FILE_LIST_DIRECTORY 0x0001u       /* same bit as FILE_READ_ACCESS */
#define NS_STATUS_END_OF_FILE ((NTSTATUS)0xC0000011)

/* The thread's stack. File calls run on it. */
#define NS_STACK_SIZE 0x10000u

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

/* ---- the module ----------------------------------------------------------------- */

VOID ns_thread_main(PVOID StartContext) {
    (void)StartContext;
    (void)ns_run_stage1();
    /* Returning ends the thread. The module stays loaded and does nothing. */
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
            EX_CREATE_FLAG_SYSTEM);

        if (NT_SUCCESS(status) && thread != NULL) {
            (void)NtClose(thread);
        }
    }
    /* Always TRUE: a failed start must never look like a failed load. */
    return TRUE;
}
