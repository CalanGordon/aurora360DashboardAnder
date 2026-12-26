/*
 * Nightsilk Stats - portable logic.
 *
 * Everything in ns_core.c is plain integer C with no console headers, so
 * the same source is compiled for the Xbox 360 and for the test computer.
 * It reaches the outside world only through the functions of
 * ns_platform.h.
 */
#ifndef NS_CORE_H
#define NS_CORE_H

typedef unsigned char ns_u8;
typedef unsigned int ns_u32;

_Static_assert(sizeof(ns_u8) == 1, "ns_u8 is one byte");
_Static_assert(sizeof(ns_u32) == 4, "ns_u32 is four bytes");

/* Files. Hdd1:\Nightsilk\ in Aurora is this folder. */
#define NS_DIR       "\\Device\\Harddisk0\\Partition1\\Nightsilk"
#define NS_PATH_OFF  NS_DIR "\\off.txt"
#define NS_PATH_BOOT NS_DIR "\\boot.txt"
#define NS_PATH_LOG  NS_DIR "\\log.txt"

/* boot.txt: one 32-byte line, "NSBOOT1 fails=N boots=NNNNNN  \r\n". */
#define NS_BOOT_SIZE 32u
/* log.txt: 32 lines of 128 bytes; the line of a start is boots % 32. */
#define NS_LOG_LINE  128u
#define NS_LOG_LINES 32u
#define NS_LOG_SIZE  (NS_LOG_LINE * NS_LOG_LINES)

/* After this many starts in a row that did not reach "good", do nothing. */
#define NS_MAX_FAILS 2u
/* The thread does nothing at all for this long after the module loads. */
#define NS_START_DELAY_MS 30000u
/* A start counts as good once the module has been loaded this long. */
#define NS_GOOD_AFTER_MS 120000u

/* What a run of the thread did. */
enum {
    NS_RUN_OK = 0,           /* stage 1: wrote the log line and cleared the count */
    NS_RUN_NO_DRIVE = 1,     /* the folder could not be opened or made */
    NS_RUN_OFF = 2,          /* off.txt exists */
    NS_RUN_GUARD = 3,        /* too many failed starts */
    NS_RUN_GUARD_WRITE = 4,  /* the count could not be saved */
    NS_RUN_INTERRUPTED = 5   /* a wait did not finish (tests only) */
};

typedef struct ns_time {
    ns_u32 year, month, day, hour, minute, second;
} ns_time;

/*
 * Seconds since 1970-01-01 UTC of a FILETIME (100 ns units since
 * 1601-01-01, as two halves). Returns 0, or 1 for a time before 1970 or
 * after 2106.
 */
int ns_filetime_to_unix(ns_u32 high, ns_u32 low, ns_u32 *seconds);

/* Calendar date and time of day (UTC) of seconds since 1970-01-01. */
void ns_unix_to_time(ns_u32 seconds, ns_time *out);

/* Reads boot.txt. Returns 0, or 1 if it is not exactly a boot.txt line. */
int ns_boot_parse(const ns_u8 *text, ns_u32 length, ns_u32 *fails, ns_u32 *boots);

/* Writes the 32 bytes of boot.txt. */
void ns_boot_format(ns_u8 out[NS_BOOT_SIZE], ns_u32 fails, ns_u32 boots);

/*
 * Writes the 128 bytes of one log line. `when` may be NULL (no clock).
 * `image` is the kernel's name of the running program; characters that
 * are not printable ASCII become '?', and it is cut to fit.
 */
void ns_log_format(ns_u8 out[NS_LOG_LINE], ns_u32 boots, const ns_time *when, const char *image);

/* The same line for stage 2, with the sensors that are switched off (a hex digit). */
void ns_log_format2(ns_u8 out[NS_LOG_LINE], ns_u32 boots, const ns_time *when, ns_u32 off, const char *image);

/*
 * The start every stage shares: the 30 second wait, the folder, off.txt
 * and the boot guard. Returns NS_RUN_OK with this start's number when the
 * thread may carry on, and the reason when it must stop.
 */
int ns_start(ns_u32 *boots_out);

/* Clears the count of failed starts: this start was good. */
void ns_mark_good(ns_u32 boots);

/* Writes this start's line into log.txt. Any failure is skipped. */
void ns_write_log_line(ns_u32 boots, int stage, ns_u32 off);

/* The whole life of the stage 1 thread. Returns an NS_RUN_ value. */
int ns_run_stage1(void);

#endif
