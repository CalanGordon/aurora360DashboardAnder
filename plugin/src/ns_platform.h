/*
 * Nightsilk Stats - what the portable logic needs from the machine.
 *
 * ns_x360.c implements these with Xbox 360 kernel calls. The tests
 * implement them with a pretend console held in memory.
 *
 * Every function returns 0 when it worked and non-zero when it did not.
 * None of them may crash or wait without limit.
 */
#ifndef NS_PLATFORM_H
#define NS_PLATFORM_H

#include "ns_core.h"

/* Waits. On the console this always returns 0. */
int ns_plat_sleep_ms(ns_u32 milliseconds);

/* The clock as a FILETIME in two halves (UTC). */
int ns_plat_time(ns_u32 *high, ns_u32 *low);

/* Opens the folder, making it if it is missing. */
int ns_plat_dir_ensure(const char *path);

/* Size of a file. Non-zero if there is no such file. */
int ns_plat_size(const char *path, ns_u32 *size);

/* Reads up to `capacity` bytes from the start of a file. */
int ns_plat_read(const char *path, void *buffer, ns_u32 capacity, ns_u32 *got);

/* Replaces a file with exactly these bytes, making it if it is missing. */
int ns_plat_write_all(const char *path, const void *buffer, ns_u32 length);

/* Overwrites bytes inside an existing file. Never makes or grows a file. */
int ns_plat_write_at(const char *path, ns_u32 offset, const void *buffer, ns_u32 length);

/* The kernel's name of the running program, NUL-terminated. */
int ns_plat_image_name(char *buffer, ns_u32 capacity);

#endif
