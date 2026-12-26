/*
 * Host tests of the portable logic (plugin/src/ns_core.c) against a
 * pretend console held in memory. Built and run by tools/ci.sh.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ns_core.h"
#include "ns_platform.h"

/* ---- test bookkeeping ------------------------------------------------------ */

static int g_pass, g_fail;
#define CHECK(condition)                                                        \
    do {                                                                        \
        if (condition) {                                                        \
            g_pass++;                                                           \
        } else {                                                                \
            g_fail++;                                                           \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);         \
        }                                                                       \
    } while (0)

/* ---- the pretend console ------------------------------------------------------ */

#define MAX_FILES 8
#define MAX_FILE_SIZE 16384
#define MAX_JOURNAL 64

typedef struct {
    char path[200];
    unsigned char data[MAX_FILE_SIZE];
    uint32_t size;
    int exists;
} fake_file;

typedef struct {
    char kind[12]; /* "write_all", "write_at" */
    char path[200];
    uint32_t offset, length;
    uint64_t at_ms;
} journal_entry;

static struct {
    int drive_present;
    int folder_exists;
    fake_file files[MAX_FILES];
    uint64_t now_ms;           /* since the module loaded */
    uint64_t unix_at_load;     /* clock when the module loaded */
    int clock_broken;
    int image_broken;
    char image[400];
    uint64_t power_cut_at_ms;  /* 0: never */
    const char *fail_write_all; /* path whose write_all fails, or NULL */
    const char *fail_write_at;
    const char *fail_read;
    journal_entry journal[MAX_JOURNAL];
    int journal_count;
    int file_calls;            /* every call that touches the drive */
    uint64_t first_file_call_ms;
} con;

static void console_reset(void) {
    memset(&con, 0, sizeof(con));
    con.drive_present = 1;
    con.unix_at_load = 1798318981u; /* 2026-12-26 21:03:01 UTC */
    strcpy(con.image, "\\Device\\Harddisk0\\Partition1\\Aurora\\Aurora.xex");
}

/* A new power-on: the drive keeps its files, everything else starts over. */
static void console_power_on(void) {
    con.now_ms = 0;
    con.power_cut_at_ms = 0;
    con.journal_count = 0;
    con.file_calls = 0;
    con.first_file_call_ms = 0;
}

static fake_file *file_find(const char *path) {
    for (int i = 0; i < MAX_FILES; i++) {
        if (con.files[i].exists && strcmp(con.files[i].path, path) == 0) {
            return &con.files[i];
        }
    }
    return NULL;
}

static fake_file *file_make(const char *path) {
    fake_file *file = file_find(path);
    if (file != NULL) {
        return file;
    }
    for (int i = 0; i < MAX_FILES; i++) {
        if (!con.files[i].exists) {
            file = &con.files[i];
            memset(file, 0, sizeof(*file));
            snprintf(file->path, sizeof(file->path), "%s", path);
            file->exists = 1;
            return file;
        }
    }
    printf("FAIL: the pretend drive is full\n");
    exit(2);
}

static void file_put(const char *path, const void *data, uint32_t size) {
    fake_file *file = file_make(path);
    memcpy(file->data, data, size);
    file->size = size;
}

static void file_delete(const char *path) {
    fake_file *file = file_find(path);
    if (file != NULL) {
        file->exists = 0;
    }
}

static int file_count(void) {
    int count = 0;
    for (int i = 0; i < MAX_FILES; i++) {
        count += con.files[i].exists;
    }
    return count;
}

static void touch_drive(void) {
    if (con.file_calls++ == 0) {
        con.first_file_call_ms = con.now_ms;
    }
}

static void journal_add(const char *kind, const char *path, uint32_t offset, uint32_t length) {
    if (con.journal_count < MAX_JOURNAL) {
        journal_entry *entry = &con.journal[con.journal_count++];
        snprintf(entry->kind, sizeof(entry->kind), "%s", kind);
        snprintf(entry->path, sizeof(entry->path), "%s", path);
        entry->offset = offset;
        entry->length = length;
        entry->at_ms = con.now_ms;
    }
}

/* ---- ns_platform.h, pretend version --------------------------------------------- */

int ns_plat_sleep_ms(ns_u32 milliseconds) {
    if (con.power_cut_at_ms != 0 && con.now_ms + milliseconds >= con.power_cut_at_ms) {
        con.now_ms = con.power_cut_at_ms;
        return 1; /* the power went: the thread never comes back */
    }
    con.now_ms += milliseconds;
    return 0;
}

int ns_plat_time(ns_u32 *high, ns_u32 *low) {
    if (con.clock_broken) {
        return 1;
    }
    uint64_t filetime = (con.unix_at_load + con.now_ms / 1000u) * 10000000ull + 116444736000000000ull;
    *high = (ns_u32)(filetime >> 32);
    *low = (ns_u32)filetime;
    return 0;
}

int ns_plat_dir_ensure(const char *path) {
    touch_drive();
    CHECK(strcmp(path, NS_DIR) == 0);
    if (!con.drive_present) {
        return 1;
    }
    con.folder_exists = 1;
    return 0;
}

int ns_plat_size(const char *path, ns_u32 *size) {
    touch_drive();
    fake_file *file = con.drive_present ? file_find(path) : NULL;
    if (file == NULL) {
        return 1;
    }
    *size = file->size;
    return 0;
}

int ns_plat_read(const char *path, void *buffer, ns_u32 capacity, ns_u32 *got) {
    touch_drive();
    fake_file *file = con.drive_present ? file_find(path) : NULL;
    if (file == NULL || (con.fail_read != NULL && strcmp(con.fail_read, path) == 0)) {
        return 1;
    }
    uint32_t count = file->size < capacity ? file->size : capacity;
    memcpy(buffer, file->data, count);
    *got = count;
    return 0;
}

int ns_plat_write_all(const char *path, const void *buffer, ns_u32 length) {
    touch_drive();
    if (!con.drive_present || !con.folder_exists || length > MAX_FILE_SIZE ||
        (con.fail_write_all != NULL && strcmp(con.fail_write_all, path) == 0)) {
        return 1;
    }
    journal_add("write_all", path, 0, length);
    file_put(path, buffer, length);
    return 0;
}

int ns_plat_write_at(const char *path, ns_u32 offset, const void *buffer, ns_u32 length) {
    touch_drive();
    fake_file *file = con.drive_present ? file_find(path) : NULL;
    if (file == NULL || (con.fail_write_at != NULL && strcmp(con.fail_write_at, path) == 0)) {
        return 1;
    }
    /* The real call could grow a file; the plugin must never ask it to. */
    CHECK(offset + length <= file->size);
    if (offset + length > file->size) {
        return 1;
    }
    journal_add("write_at", path, offset, length);
    memcpy(file->data + offset, buffer, length);
    return 0;
}

int ns_plat_image_name(char *buffer, ns_u32 capacity) {
    if (con.image_broken) {
        return 1;
    }
    snprintf(buffer, capacity, "%s", con.image);
    return 0;
}

/* ---- helpers for the checks -------------------------------------------------------- */

static int file_is(const char *path, const char *text) {
    fake_file *file = file_find(path);
    return file != NULL && file->size == strlen(text) && memcmp(file->data, text, file->size) == 0;
}

/* The log line in slot `slot`, without its padding and line end. */
static const char *log_line(uint32_t slot) {
    static char line[NS_LOG_LINE + 1];
    fake_file *file = file_find(NS_PATH_LOG);
    line[0] = 0;
    if (file == NULL || file->size != NS_LOG_SIZE) {
        return line;
    }
    memcpy(line, file->data + slot * NS_LOG_LINE, NS_LOG_LINE);
    line[NS_LOG_LINE] = 0;
    for (int i = NS_LOG_LINE - 1; i >= 0 && (line[i] == ' ' || line[i] == '\r' || line[i] == '\n'); i--) {
        line[i] = 0;
    }
    return line;
}

/* Every line of log.txt is 126 printable characters, then CR LF. */
static int log_is_well_formed(void) {
    fake_file *file = file_find(NS_PATH_LOG);
    if (file == NULL || file->size != NS_LOG_SIZE) {
        return 0;
    }
    for (uint32_t i = 0; i < NS_LOG_SIZE; i++) {
        uint32_t column = i % NS_LOG_LINE;
        unsigned char c = file->data[i];
        if (column == NS_LOG_LINE - 2 ? c != '\r' : column == NS_LOG_LINE - 1 ? c != '\n' : (c < ' ' || c > '~')) {
            return 0;
        }
    }
    return 1;
}

static uint32_t rng_state = 0x1234567u;
static uint32_t rng(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

/* ---- tests ------------------------------------------------------------------------- */

static void check_time_value(uint32_t seconds) {
    ns_time got;
    time_t t = (time_t)seconds;
    struct tm *want = gmtime(&t);

    ns_unix_to_time(seconds, &got);
    CHECK(got.year == (uint32_t)want->tm_year + 1900u && got.month == (uint32_t)want->tm_mon + 1u &&
          got.day == (uint32_t)want->tm_mday && got.hour == (uint32_t)want->tm_hour &&
          got.minute == (uint32_t)want->tm_min && got.second == (uint32_t)want->tm_sec);

    uint64_t filetime = (uint64_t)seconds * 10000000ull + 116444736000000000ull + (rng() % 10000000u);
    ns_u32 back = 0;
    CHECK(ns_filetime_to_unix((ns_u32)(filetime >> 32), (ns_u32)filetime, &back) == 0 && back == seconds);
}

static void test_time(void) {
    static const uint32_t edges[] = {0u, 1u, 59u, 86399u, 86400u, 951782399u, 951782400u, 951868800u,
                                     1798318981u, 2147483647u, 2147483648u, 4107542399u, 4294967295u};
    for (size_t i = 0; i < sizeof(edges) / sizeof(edges[0]); i++) {
        check_time_value(edges[i]);
    }
    for (int i = 0; i < 200000; i++) {
        check_time_value(rng());
    }
    /* Every day from 1970 to 2106, at noon. */
    for (uint32_t day = 0; day < 49710u; day++) {
        check_time_value(day * 86400u + 43200u);
    }
    ns_u32 seconds = 7;
    CHECK(ns_filetime_to_unix(0, 0, &seconds) == 1);                    /* 1601 */
    CHECK(ns_filetime_to_unix(0x019DB1DEu, 0xD53E7FFFu, &seconds) == 1); /* just before 1970 */
    CHECK(ns_filetime_to_unix(0x019DB1DEu, 0xD53E8000u, &seconds) == 0 && seconds == 0);
    CHECK(ns_filetime_to_unix(0xFFFFFFFFu, 0xFFFFFFFFu, &seconds) == 1); /* far future */
    uint64_t past_2106 = 4294967296ull * 10000000ull + 116444736000000000ull;
    CHECK(ns_filetime_to_unix((ns_u32)(past_2106 >> 32), (ns_u32)past_2106, &seconds) == 1);
}

static void test_boot_file(void) {
    ns_u8 line[NS_BOOT_SIZE];
    ns_u32 fails, boots;

    ns_boot_format(line, 0, 1);
    CHECK(memcmp(line, "NSBOOT1 fails=0 boots=000001  \r\n", NS_BOOT_SIZE) == 0);
    ns_boot_format(line, 2, 999999);
    CHECK(memcmp(line, "NSBOOT1 fails=2 boots=999999  \r\n", NS_BOOT_SIZE) == 0);
    ns_boot_format(line, 77, 1000001);
    CHECK(memcmp(line, "NSBOOT1 fails=9 boots=000001  \r\n", NS_BOOT_SIZE) == 0);

    for (uint32_t f = 0; f <= 9; f++) {
        for (uint32_t b = 0; b < 1000000u; b += 7919u) {
            ns_boot_format(line, f, b);
            fails = boots = 12345;
            CHECK(ns_boot_parse(line, NS_BOOT_SIZE, &fails, &boots) == 0 && fails == f && boots == b);
        }
    }
    /* Wrong lengths. */
    ns_boot_format(line, 1, 5);
    CHECK(ns_boot_parse(line, 0, &fails, &boots) == 1);
    CHECK(ns_boot_parse(line, NS_BOOT_SIZE - 1, &fails, &boots) == 1);
    CHECK(ns_boot_parse(line, NS_BOOT_SIZE + 1, &fails, &boots) == 1);
    /* Any one changed byte is either refused or is itself a valid line. */
    for (uint32_t at = 0; at < NS_BOOT_SIZE; at++) {
        for (int value = 0; value < 256; value++) {
            ns_u8 changed[NS_BOOT_SIZE];
            ns_u8 again[NS_BOOT_SIZE];
            memcpy(changed, line, NS_BOOT_SIZE);
            changed[at] = (ns_u8)value;
            if (ns_boot_parse(changed, NS_BOOT_SIZE, &fails, &boots) == 0) {
                ns_boot_format(again, fails, boots);
                CHECK(memcmp(again, changed, NS_BOOT_SIZE) == 0);
            }
        }
    }
    /* Rubbish. */
    for (int i = 0; i < 100000; i++) {
        ns_u8 rubbish[NS_BOOT_SIZE];
        ns_u8 again[NS_BOOT_SIZE];
        for (uint32_t at = 0; at < NS_BOOT_SIZE; at++) {
            rubbish[at] = (ns_u8)rng();
        }
        if (ns_boot_parse(rubbish, NS_BOOT_SIZE, &fails, &boots) == 0) {
            ns_boot_format(again, fails, boots);
            CHECK(memcmp(again, rubbish, NS_BOOT_SIZE) == 0);
        }
    }
}

static void test_log_line(void) {
    ns_u8 line[NS_LOG_LINE + 8];
    ns_time when = {2026, 12, 26, 21, 4, 11};
    char text[NS_LOG_LINE + 1];

    memset(line, 0xAA, sizeof(line));
    ns_log_format(line, 12, &when, "\\Device\\Harddisk0\\Partition1\\Aurora\\Aurora.xex");
    memcpy(text, line, NS_LOG_LINE);
    text[NS_LOG_LINE] = 0;
    CHECK(strncmp(text,
                  "#000012 2026-12-26 21:04:11Z NS stage1 ok img=\\Device\\Harddisk0\\Partition1\\Aurora\\Aurora.xex ",
                  93) == 0);
    CHECK(line[NS_LOG_LINE - 2] == '\r' && line[NS_LOG_LINE - 1] == '\n');
    CHECK(line[NS_LOG_LINE] == 0xAA); /* nothing written past the line */

    /* No clock, no name. */
    ns_log_format(line, 1000007, NULL, NULL);
    CHECK(memcmp(line, "#000007 0000-00-00 00:00:00Z NS stage1 ok img= ", 47) == 0);
    CHECK(line[NS_LOG_LINE] == 0xAA);

    /* A name that is too long and has unprintable bytes. */
    char name[400];
    for (size_t i = 0; i < sizeof(name) - 1; i++) {
        name[i] = (char)(i % 5 == 0 ? 0x01 + (int)(i % 30) : 'A' + (int)(i % 26));
    }
    name[1] = (char)0xFF;
    name[sizeof(name) - 1] = 0;
    ns_log_format(line, 3, &when, name);
    CHECK(line[NS_LOG_LINE - 2] == '\r' && line[NS_LOG_LINE - 1] == '\n' && line[NS_LOG_LINE] == 0xAA);
    int printable = 1;
    for (uint32_t i = 0; i < NS_LOG_LINE - 2; i++) {
        printable &= line[i] >= ' ' && line[i] <= '~';
    }
    CHECK(printable);
    CHECK(line[46] == '?' && line[47] == '?' && line[48] == 'C'); /* 0x01, 0xFF, then 'C' */
    CHECK(line[NS_LOG_LINE - 3] != ' ');                         /* filled to the end */
}

static void test_first_boot(void) {
    console_reset();
    console_power_on();
    CHECK(ns_run_stage1() == NS_RUN_OK);
    CHECK(con.first_file_call_ms == 30000);           /* nothing touched for 30 s */
    CHECK(con.now_ms == 120000);                      /* finished at two minutes */
    CHECK(file_count() == 2);
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000001  \r\n"));
    CHECK(log_is_well_formed());
    /* 21:03:01 + 30 s */
    CHECK(strcmp(log_line(1),
                 "#000001 2026-12-26 21:03:31Z NS stage1 ok img=\\Device\\Harddisk0\\Partition1\\Aurora\\Aurora.xex") == 0);
    CHECK(strcmp(log_line(0), "") == 0 && strcmp(log_line(2), "") == 0);
    /* Order: count saved first, then the log, then the count cleared. */
    CHECK(con.journal_count == 3);
    CHECK(strcmp(con.journal[0].kind, "write_all") == 0 && strcmp(con.journal[0].path, NS_PATH_BOOT) == 0 &&
          con.journal[0].at_ms == 30000 && con.journal[0].length == NS_BOOT_SIZE);
    CHECK(strcmp(con.journal[1].kind, "write_all") == 0 && strcmp(con.journal[1].path, NS_PATH_LOG) == 0 &&
          con.journal[1].length == NS_LOG_SIZE);
    CHECK(strcmp(con.journal[2].kind, "write_at") == 0 && strcmp(con.journal[2].path, NS_PATH_BOOT) == 0 &&
          con.journal[2].at_ms == 120000 && con.journal[2].length == NS_BOOT_SIZE);
}

static void test_later_boots(void) {
    char want[64];

    console_reset();
    for (uint32_t boot = 1; boot <= 100; boot++) {
        console_power_on();
        con.unix_at_load += 3600;
        CHECK(ns_run_stage1() == NS_RUN_OK);
        snprintf(want, sizeof(want), "NSBOOT1 fails=0 boots=%06u  \r\n", boot);
        CHECK(file_is(NS_PATH_BOOT, want));
        CHECK(log_is_well_formed()); /* always 4096 bytes: it never grows */
        snprintf(want, sizeof(want), "#%06u ", boot);
        CHECK(strncmp(log_line(boot % NS_LOG_LINES), want, 8) == 0);
        if (boot > 1) {
            /* Later boots change one 128-byte line in place. */
            CHECK(con.journal_count == 3 && strcmp(con.journal[1].kind, "write_at") == 0 &&
                  con.journal[1].offset == (boot % NS_LOG_LINES) * NS_LOG_LINE &&
                  con.journal[1].length == NS_LOG_LINE);
            /* The line of the boot before is still there. */
            snprintf(want, sizeof(want), "#%06u ", boot - 1);
            CHECK(strncmp(log_line((boot - 1) % NS_LOG_LINES), want, 8) == 0);
        }
        CHECK(file_count() == 2);
    }
}

static void test_missing_drive(void) {
    console_reset();
    console_power_on();
    con.drive_present = 0;
    CHECK(ns_run_stage1() == NS_RUN_NO_DRIVE);
    CHECK(con.journal_count == 0 && file_count() == 0);
    CHECK(con.file_calls == 1 && con.first_file_call_ms == 30000);
    CHECK(con.now_ms == 30000); /* it gave up at once, without a second wait */
}

static void test_off_switch(void) {
    console_reset();
    console_power_on();
    con.folder_exists = 1;
    file_put(NS_PATH_OFF, "", 0);
    CHECK(ns_run_stage1() == NS_RUN_OFF);
    CHECK(con.journal_count == 0 && file_count() == 1);

    /* Also with a boot.txt and log.txt already there: both stay untouched. */
    file_put(NS_PATH_BOOT, "NSBOOT1 fails=1 boots=000041  \r\n", NS_BOOT_SIZE);
    console_power_on();
    CHECK(ns_run_stage1() == NS_RUN_OFF);
    CHECK(con.journal_count == 0 && file_is(NS_PATH_BOOT, "NSBOOT1 fails=1 boots=000041  \r\n"));

    /* Deleting off.txt switches it back on. */
    file_delete(NS_PATH_OFF);
    console_power_on();
    CHECK(ns_run_stage1() == NS_RUN_OK);
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000042  \r\n"));
}

static void test_damaged_files(void) {
    static const char *const bad_boot[] = {
        "", "x", "NSBOOT1 fails=0 boots=000001  \r", "NSBOOT1 fails=0 boots=000001  \r\n\n",
        "NSBOOT2 fails=0 boots=000001  \r\n", "NSBOOT1 fails=x boots=000001  \r\n",
        "NSBOOT1 fails=2 boots=00000   \r\n",
        "\xFF\xFE\xFD\xFC\xFB\xFA\xF9\xF8\xF7\xF6\xF5\xF4\xF3\xF2\xF1\xF0\xFF\xFE\xFD\xFC\xFB\xFA\xF9\xF8\xF7\xF6\xF5\xF4\xF3\xF2\xF1\xF0"};
    for (size_t i = 0; i < sizeof(bad_boot) / sizeof(bad_boot[0]); i++) {
        console_reset();
        console_power_on();
        con.folder_exists = 1;
        file_put(NS_PATH_BOOT, bad_boot[i], (uint32_t)strlen(bad_boot[i]));
        CHECK(ns_run_stage1() == NS_RUN_OK);
        CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000001  \r\n"));
        CHECK(log_is_well_formed());
    }
    /* A huge boot.txt full of rubbish. */
    console_reset();
    console_power_on();
    con.folder_exists = 1;
    unsigned char rubbish[MAX_FILE_SIZE];
    for (size_t i = 0; i < sizeof(rubbish); i++) {
        rubbish[i] = (unsigned char)rng();
    }
    file_put(NS_PATH_BOOT, rubbish, sizeof(rubbish));
    CHECK(ns_run_stage1() == NS_RUN_OK);
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000001  \r\n"));

    /* log.txt of the wrong size is replaced by a fresh 4096-byte one. */
    static const uint32_t bad_sizes[] = {0, 1, 127, 128, 4095, 4097, 8192, MAX_FILE_SIZE};
    for (size_t i = 0; i < sizeof(bad_sizes) / sizeof(bad_sizes[0]); i++) {
        console_reset();
        console_power_on();
        con.folder_exists = 1;
        file_put(NS_PATH_LOG, rubbish, bad_sizes[i]);
        CHECK(ns_run_stage1() == NS_RUN_OK);
        CHECK(log_is_well_formed());
        CHECK(strncmp(log_line(1), "#000001 ", 8) == 0);
    }
    /* log.txt of the right size but full of rubbish: only its own line is touched. */
    console_reset();
    console_power_on();
    con.folder_exists = 1;
    file_put(NS_PATH_LOG, rubbish, NS_LOG_SIZE);
    CHECK(ns_run_stage1() == NS_RUN_OK);
    fake_file *log = file_find(NS_PATH_LOG);
    CHECK(log != NULL && log->size == NS_LOG_SIZE);
    CHECK(log != NULL && memcmp(log->data, rubbish, NS_LOG_LINE) == 0);
    CHECK(log != NULL && memcmp(log->data + 2 * NS_LOG_LINE, rubbish + 2 * NS_LOG_LINE, NS_LOG_SIZE - 2 * NS_LOG_LINE) == 0);
    CHECK(log != NULL && memcmp(log->data + NS_LOG_LINE, "#000001 ", 8) == 0);
}

static void test_failed_starts(void) {
    console_reset();

    /* Start 1: the console dies one minute in. */
    console_power_on();
    con.power_cut_at_ms = 60000;
    CHECK(ns_run_stage1() == NS_RUN_INTERRUPTED);
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=1 boots=000001  \r\n"));

    /* Start 2: the same again. */
    console_power_on();
    con.power_cut_at_ms = 60000;
    CHECK(ns_run_stage1() == NS_RUN_INTERRUPTED);
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=2 boots=000002  \r\n"));

    /* Starts 3 to 6: it now does nothing at all, and writes nothing. */
    for (int i = 0; i < 4; i++) {
        console_power_on();
        CHECK(ns_run_stage1() == NS_RUN_GUARD);
        CHECK(con.journal_count == 0);
        CHECK(con.now_ms == 30000);
        CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=2 boots=000002  \r\n"));
    }

    /* Deleting boot.txt lets it run again. */
    file_delete(NS_PATH_BOOT);
    console_power_on();
    CHECK(ns_run_stage1() == NS_RUN_OK);
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000001  \r\n"));

    /* One failed start followed by a good one clears the count. */
    console_power_on();
    con.power_cut_at_ms = 45000;
    CHECK(ns_run_stage1() == NS_RUN_INTERRUPTED);
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=1 boots=000002  \r\n"));
    console_power_on();
    CHECK(ns_run_stage1() == NS_RUN_OK);
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000003  \r\n"));

    /* Power lost during the first 30 s: nothing was touched, nothing counted. */
    console_power_on();
    con.power_cut_at_ms = 10000;
    CHECK(ns_run_stage1() == NS_RUN_INTERRUPTED);
    CHECK(con.file_calls == 0 && con.journal_count == 0);
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000003  \r\n"));
}

static void test_failed_calls(void) {
    /* The count cannot be saved: stop, and do not write the log. */
    console_reset();
    console_power_on();
    con.fail_write_all = NS_PATH_BOOT;
    CHECK(ns_run_stage1() == NS_RUN_GUARD_WRITE);
    CHECK(con.journal_count == 0 && file_count() == 0);

    /* The log cannot be written: carry on, and still clear the count. */
    console_reset();
    console_power_on();
    con.fail_write_all = NS_PATH_LOG;
    CHECK(ns_run_stage1() == NS_RUN_OK);
    CHECK(file_find(NS_PATH_LOG) == NULL);
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000001  \r\n"));

    /* The in-place log write fails: fall back to a fresh file. */
    console_reset();
    console_power_on();
    CHECK(ns_run_stage1() == NS_RUN_OK);
    console_power_on();
    con.fail_write_at = NS_PATH_LOG;
    CHECK(ns_run_stage1() == NS_RUN_OK);
    CHECK(log_is_well_formed() && strncmp(log_line(2), "#000002 ", 8) == 0);

    /* Clearing the count in place fails: the whole file is rewritten instead. */
    console_reset();
    console_power_on();
    con.fail_write_at = NS_PATH_BOOT;
    CHECK(ns_run_stage1() == NS_RUN_OK);
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000001  \r\n"));

    /* boot.txt exists but cannot be read: treated as a fresh start. */
    console_reset();
    console_power_on();
    con.folder_exists = 1;
    file_put(NS_PATH_BOOT, "NSBOOT1 fails=1 boots=000009  \r\n", NS_BOOT_SIZE);
    con.fail_read = NS_PATH_BOOT;
    CHECK(ns_run_stage1() == NS_RUN_OK);
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000001  \r\n"));

    /* No clock and no program name: the line is still written. */
    console_reset();
    console_power_on();
    con.clock_broken = 1;
    con.image_broken = 1;
    CHECK(ns_run_stage1() == NS_RUN_OK);
    CHECK(strcmp(log_line(1), "#000001 0000-00-00 00:00:00Z NS stage1 ok img=") == 0);

    /* A clock that was never set and sits at the start of 1970. */
    console_reset();
    console_power_on();
    con.unix_at_load = 0;
    con.clock_broken = 0;
    CHECK(ns_run_stage1() == NS_RUN_OK);
    CHECK(strncmp(log_line(1), "#000001 1970-01-01 00:00:30Z", 28) == 0);

    /* A very long program name with odd bytes. */
    console_reset();
    console_power_on();
    memset(con.image, 'x', sizeof(con.image) - 1);
    con.image[3] = '\t';
    CHECK(ns_run_stage1() == NS_RUN_OK);
    CHECK(log_is_well_formed());
}

int main(void) {
    test_time();
    test_boot_file();
    test_log_line();
    test_first_boot();
    test_later_boots();
    test_missing_drive();
    test_off_switch();
    test_damaged_files();
    test_failed_starts();
    test_failed_calls();
    printf("host tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
