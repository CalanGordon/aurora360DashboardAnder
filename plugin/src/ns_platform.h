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

/* ---- stage 2 ---------------------------------------------------------------- */

/*
 * Replaces the contents of a file that already exists. Never makes a
 * file: non-zero if there is none.
 */
int ns_plat_write_existing(const char *path, const void *buffer, ns_u32 length);

/*
 * The 16-byte reply of the one temperature query (SMC command 0x07).
 * Non-zero if the reply is not an answer to that query.
 */
int ns_plat_temps(ns_u8 reply[16]);

/* Memory, in pages as the kernel counts them. */
int ns_plat_memory(ns_u32 *total, ns_u32 *title_free, ns_u32 *system_free);

/*
 * Bytes received and sent since power-on by one network device (1 wired,
 * 2 wireless), each as the two halves of a 64-bit count, high half first.
 */
int ns_plat_net(ns_u32 device, ns_u32 received[2], ns_u32 sent[2]);

/* The title id of the running program, 0 for none. */
int ns_plat_title(ns_u32 *title);

#endif
