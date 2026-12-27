/*
 * Host tests of stage 2 (plugin/src/ns_stage2.c) against a pretend
 * console held in memory: a drive, a clock, sensors that follow a known
 * formula, and the one program the recorder was loaded into. One run of
 * the thread is one run of that program; the program closing is the
 * thread stopping wherever it happens to be.
 *
 * The expected file contents are worked out here separately, with
 * ordinary 64-bit maths and printf, and compared byte for byte.
 */
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ns_core.h"
#include "ns_platform.h"
#include "ns_stage2.h"

static int g_pass, g_fail;
#define CHECK(condition)                                                        \
    do {                                                                        \
        if (condition) {                                                        \
            g_pass++;                                                           \
        } else {                                                                \
            g_fail++;                                                           \
            if (g_fail < 60) {                                                  \
                printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);     \
            }                                                                   \
        }                                                                       \
    } while (0)

#define AURORA "\\Device\\Harddisk0\\Partition1\\Aurora\\Aurora.xex"
#define HALO "\\Device\\Harddisk0\\Partition1\\Games\\Halo 3\\default.xex"
#define FORZA "\\Device\\Usb0\\Games\\Forza Motorsport 4 (disc 2)\\a very long folder name\\game.xex"

/* ---- the pretend console ------------------------------------------------------ */

#define MAX_FILES 10
#define MAX_FILE_SIZE 40000
#define MAX_JOURNAL 60000
#define MAX_PROGRAMS 1200

typedef struct {
    char path[400];
    unsigned char data[MAX_FILE_SIZE];
    uint32_t size;
    int exists;
} fake_file;

typedef struct {
    char kind;       /* 'A' write_all, 'P' write_at (in place) */
    int file;        /* index into con.files */
    uint32_t offset, length;
    uint64_t at_ms;
    int in_game;
} journal_entry;

typedef struct {
    uint64_t from_ms;
    uint32_t title;
    char image[400];
    int game; /* what the tests expect the plugin to make of it */
} program_t;

static struct {
    int drive_present, folder_exists;
    fake_file files[MAX_FILES];
    uint64_t now_ms, unix_at_load, power_cut_at_ms;
    int clock_broken, image_broken, title_broken;
    unsigned sensor_fail;      /* bit (sensor - 1): the call reports failure */
    uint64_t net_restart_ms;   /* from this time the network counters count from zero again */
    unsigned sensor_kill;      /* sensor whose call takes the console down, or 0 */
    int sensor_calls[NS_SENSOR_COUNT + 1];
    int page_mode;             /* 0: 4 KB pages, 1: 64 KB pages, 2: nonsense */
    uint64_t net_reset_at_ms;  /* the wired counters start again here, or 0 */
    const char *fail_write;    /* a path whose writes fail, or NULL */
    int fail_all_writes;
    int file_calls;
    uint64_t first_file_call_ms;
    jmp_buf died;
    program_t programs[MAX_PROGRAMS];
    int program_count;
    journal_entry journal[MAX_JOURNAL];
    int journal_count;
} con;

static void console_reset(void) {
    memset(&con, 0, sizeof(con));
    con.drive_present = 1;
    con.unix_at_load = 1798318981u; /* 2026-12-26 21:03:01 UTC */
}

static void console_power_on(void) {
    con.now_ms = 0;
    con.power_cut_at_ms = 0;
    con.journal_count = 0;
    con.file_calls = 0;
    con.first_file_call_ms = 0;
    con.program_count = 0;
    memset(con.sensor_calls, 0, sizeof(con.sensor_calls));
}

static void program_add(uint64_t from_ms, uint32_t title, const char *image, int game) {
    program_t *program = &con.programs[con.program_count++];
    if (con.program_count > MAX_PROGRAMS) {
        printf("FAIL: too many programs\n");
        exit(2);
    }
    program->from_ms = from_ms;
    program->title = title;
    snprintf(program->image, sizeof(program->image), "%s", image);
    program->game = game;
}

static const program_t *program_at(uint64_t ms) {
    const program_t *found = &con.programs[0];
    for (int i = 0; i < con.program_count; i++) {
        if (con.programs[i].from_ms <= ms) {
            found = &con.programs[i];
        }
    }
    return found;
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

static uint32_t file_size(const char *path) {
    fake_file *file = file_find(path);
    return file == NULL ? 0xFFFFFFFFu : file->size;
}

/* The only paths the plugin may ever name: those in its own folder. */
static void check_path(const char *path) {
    int ok = strncmp(path, NS_DIR "\\", strlen(NS_DIR) + 1) == 0;

    CHECK(ok);
    if (!ok && g_fail < 60) {
        printf("     path: %s\n", path);
    }
    if (con.file_calls++ == 0) {
        con.first_file_call_ms = con.now_ms;
    }
}

static void journal_add(char kind, fake_file *file, uint32_t offset, uint32_t length) {
    if (con.journal_count < MAX_JOURNAL) {
        journal_entry *entry = &con.journal[con.journal_count++];
        entry->kind = kind;
        entry->file = (int)(file - con.files);
        entry->offset = offset;
        entry->length = length;
        entry->at_ms = con.now_ms;
        entry->in_game = program_at(con.now_ms)->game;
    } else {
        printf("FAIL: journal full\n");
        exit(2);
    }
}

/* ---- the sensors' formula ----------------------------------------------------------- */

typedef struct {
    uint8_t smc[16];
    uint32_t pages[3];
    uint64_t net[2][2]; /* device, received / sent */
} sensors_t;

static void sensors_at(uint64_t ms, sensors_t *out) {
    uint64_t s = ms / 1000u;

    memset(out, 0, sizeof(*out));
    out->smc[0] = 0x07;
    for (int i = 0; i < 4; i++) {
        out->smc[1 + i * 2] = (uint8_t)(s * 37u + (uint64_t)i * 61u);
        out->smc[2 + i * 2] = (uint8_t)(40u + (unsigned)i * 5u + (s / 20u) % 25u);
    }
    out->smc[9] = (uint8_t)(35u + s % 40u);
    if (con.page_mode == 0) {
        out->pages[0] = 131072u;
        out->pages[1] = 60000u - (uint32_t)(s % 4000u) * 8u;
        out->pages[2] = 3000u;
    } else if (con.page_mode == 1) {
        out->pages[0] = 8192u;
        out->pages[1] = 3000u - (uint32_t)(s % 1000u);
        out->pages[2] = 100u;
    } else {
        out->pages[0] = 7u;
        out->pages[1] = 0xFFFFFFFFu;
        out->pages[2] = 0u;
    }
    out->net[0][0] = 5000000000ull + ms * 1500u;
    out->net[0][1] = ms * 130u;
    if (con.net_reset_at_ms != 0 && ms >= con.net_reset_at_ms) {
        out->net[0][0] = (ms - con.net_reset_at_ms) * 1500u;
        out->net[0][1] = (ms - con.net_reset_at_ms) * 130u;
    }
    out->net[1][0] = ms * 3u;
    out->net[1][1] = ms;
}

static int sensor_called(unsigned sensor) {
    con.sensor_calls[sensor]++;
    if (con.sensor_kill == sensor) {
        longjmp(con.died, 1); /* the console is gone: nothing after this runs */
    }
    return (con.sensor_fail >> (sensor - 1u)) & 1u;
}

/* ---- ns_platform.h, pretend version --------------------------------------------- */

int ns_plat_sleep_ms(ns_u32 milliseconds) {
    if (con.power_cut_at_ms != 0 && con.now_ms + milliseconds >= con.power_cut_at_ms) {
        con.now_ms = con.power_cut_at_ms;
        return 1;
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
    CHECK(strcmp(path, NS_DIR) == 0);
    if (con.file_calls++ == 0) {
        con.first_file_call_ms = con.now_ms;
    }
    if (!con.drive_present) {
        return 1;
    }
    con.folder_exists = 1;
    return 0;
}

int ns_plat_size(const char *path, ns_u32 *size) {
    check_path(path);
    fake_file *file = con.drive_present ? file_find(path) : NULL;
    if (file == NULL) {
        return 1;
    }
    *size = file->size;
    return 0;
}

int ns_plat_read(const char *path, void *buffer, ns_u32 capacity, ns_u32 *got) {
    check_path(path);
    fake_file *file = con.drive_present ? file_find(path) : NULL;
    if (file == NULL) {
        return 1;
    }
    uint32_t count = file->size < capacity ? file->size : capacity;
    memcpy(buffer, file->data, count);
    *got = count;
    return 0;
}

static int write_fails(const char *path) {
    return !con.drive_present || con.fail_all_writes || (con.fail_write != NULL && strcmp(con.fail_write, path) == 0);
}

int ns_plat_write_all(const char *path, const void *buffer, ns_u32 length) {
    check_path(path);
    /* Only the plugin's own folder may ever get a new file. */
    CHECK(strncmp(path, NS_DIR "\\", strlen(NS_DIR) + 1) == 0);
    if (write_fails(path) || !con.folder_exists || length > MAX_FILE_SIZE) {
        return 1;
    }
    file_put(path, buffer, length);
    journal_add('A', file_find(path), 0, length);
    return 0;
}

int ns_plat_write_at(const char *path, ns_u32 offset, const void *buffer, ns_u32 length) {
    check_path(path);
    fake_file *file = con.drive_present ? file_find(path) : NULL;
    if (file == NULL || write_fails(path)) {
        return 1;
    }
    CHECK(offset + length <= file->size); /* the real call would grow the file */
    if (offset + length > file->size) {
        return 1;
    }
    memcpy(file->data + offset, buffer, length);
    journal_add('P', file, offset, length);
    return 0;
}

int ns_plat_image_name(char *buffer, ns_u32 capacity) {
    if (con.image_broken) {
        return 1;
    }
    snprintf(buffer, capacity, "%s", program_at(con.now_ms)->image);
    return 0;
}

int ns_plat_title(ns_u32 *title) {
    if (con.title_broken) {
        return 1;
    }
    *title = program_at(con.now_ms)->title;
    return 0;
}

int ns_plat_temps(ns_u8 reply[16]) {
    sensors_t s;
    if (sensor_called(NS_SENSOR_TEMPS)) {
        return 1;
    }
    sensors_at(con.now_ms, &s);
    memcpy(reply, s.smc, 16);
    return 0;
}

int ns_plat_memory(ns_u32 *total, ns_u32 *title_free, ns_u32 *system_free) {
    sensors_t s;
    if (sensor_called(NS_SENSOR_MEMORY)) {
        return 1;
    }
    sensors_at(con.now_ms, &s);
    *total = s.pages[0];
    *title_free = s.pages[1];
    *system_free = s.pages[2];
    return 0;
}

int ns_plat_net(ns_u32 device, ns_u32 received[2], ns_u32 sent[2]) {
    sensors_t s;
    CHECK(device == 1u || device == 2u);
    if (sensor_called(device == 1u ? NS_SENSOR_WIRED : NS_SENSOR_WIFI)) {
        return 1;
    }
    sensors_at(con.now_ms, &s);
    if (con.net_restart_ms != 0 && con.now_ms >= con.net_restart_ms) {
        sensors_t at_restart;

        sensors_at(con.net_restart_ms, &at_restart);
        s.net[device - 1u][0] -= at_restart.net[device - 1u][0];
        s.net[device - 1u][1] -= at_restart.net[device - 1u][1];
    }
    received[0] = (ns_u32)(s.net[device - 1u][0] >> 32);
    received[1] = (ns_u32)s.net[device - 1u][0];
    sent[0] = (ns_u32)(s.net[device - 1u][1] >> 32);
    sent[1] = (ns_u32)s.net[device - 1u][1];
    return 0;
}

/* ---- running it ------------------------------------------------------------------ */

enum { RAN_CUT = 100, RAN_DIED = 101 };

/* One run of the program, which closes at `cut_ms`. Returns an NS_RUN_ value, RAN_CUT or RAN_DIED. */
static int run_until(uint64_t cut_ms) {
    int result;

    con.now_ms = 0;
    con.power_cut_at_ms = cut_ms;
    con.journal_count = 0;
    con.file_calls = 0;
    con.first_file_call_ms = 0;
    memset(con.sensor_calls, 0, sizeof(con.sensor_calls));
    if (setjmp(con.died) != 0) {
        return RAN_DIED;
    }
    result = ns_run_stage2();
    return result == NS_RUN_INTERRUPTED ? RAN_CUT : result;
}

/* A new run of one program. */
static void game(uint32_t title, const char *image) {
    console_power_on();
    program_add(0, title, image, 1);
}

/* ---- what the files should hold, worked out separately -------------------------------- */

/*
 * When the recorder writes, by time since the program was loaded:
 * readings at 35 s, 40 s, ...; boot.txt at 2:00; then one write at each
 * whole minute, taking turns: the program's line in games.txt at 3:00,
 * 5:00 ... and now.txt at 4:00, 6:00 ...
 */
static int minute_is_now(uint64_t ms) {
    uint64_t slot = (ms - 120000u) / 60000u;
    return slot >= 2u && slot % 2u == 0u;
}

/* The time of the last write of the line before the program closed at `cut`, or 0. */
static uint64_t last_line_write(uint64_t cut) {
    uint64_t found = 0;
    for (uint64_t t = 180000u; t < cut; t += 60000u) {
        if (!minute_is_now(t)) {
            found = t;
        }
    }
    return found;
}

static uint64_t last_now_write(uint64_t cut) {
    uint64_t found = 0;
    for (uint64_t t = 240000u; t < cut; t += 60000u) {
        if (minute_is_now(t)) {
            found = t;
        }
    }
    return found;
}

/* How many readings there have been by the time of a write at `ms`. */
static uint32_t ticks_at(uint64_t ms) {
    return (uint32_t)((ms - 30000u) / 5000u);
}

/*
 * The speed line of now.txt for the reading at `ms`: what the counters of
 * the working network devices (bit 0 wired, bit 1 wireless) gained in the
 * 5 seconds before, as kB per second.
 */
static const char *expect_speed(uint64_t ms, unsigned devices) {
    static char text[96];
    sensors_t now, before;
    uint64_t gained[2] = {0, 0};

    if (devices == 0) {
        return "speed none";
    }
    sensors_at(ms, &now);
    sensors_at(ms - 5000u, &before);
    for (unsigned device = 0; device < 2; device++) {
        if (devices & (1u << device)) {
            gained[0] += now.net[device][0] - before.net[device][0];
            gained[1] += now.net[device][1] - before.net[device][1];
        }
    }
    snprintf(text, sizeof(text), "speed down=%06u.%u up=%06u.%u kB/s", (unsigned)(gained[0] * 10u / 5120u / 10u),
             (unsigned)(gained[0] * 10u / 5120u % 10u), (unsigned)(gained[1] * 10u / 5120u / 10u),
             (unsigned)(gained[1] * 10u / 5120u % 10u));
    return text;
}

/* Network speed at the reading at `ms`, in tenths of a kB per second. */
static void speed_at(uint64_t ms, unsigned devices, uint32_t out[2]) {
    sensors_t now, before;
    uint64_t gained[2] = {0, 0};

    sensors_at(ms, &now);
    sensors_at(ms - 5000u, &before);
    for (unsigned device = 0; device < 2; device++) {
        if (devices & (1u << device)) {
            gained[0] += now.net[device][0] - before.net[device][0];
            gained[1] += now.net[device][1] - before.net[device][1];
        }
    }
    out[0] = (uint32_t)(gained[0] / 512u);
    out[1] = (uint32_t)(gained[1] / 512u);
}

/*
 * now.txt's line for the point of the last ten minutes taken at `ms` (a
 * whole 10 seconds since loading). `sensors` is a mask of the sensors that
 * work, as for expect_line. The speed is the average of the two readings
 * the point covers; the reading at 35 s, the first, has no speed.
 */
static const char *expect_point(uint64_t ms, unsigned sensors) {
    static char text[240];
    char temps[4][32];
    char memory[32];
    char speed[2][32];
    sensors_t s;
    unsigned devices = (sensors >> 2) & 3u;

    sensors_at(ms, &s);
    for (int i = 0; i < 4; i++) {
        if (sensors & 1u) {
            snprintf(temps[i], sizeof(temps[i]), "%03u.%u", s.smc[2 + i * 2], s.smc[1 + i * 2] * 10u / 256u);
        } else {
            snprintf(temps[i], sizeof(temps[i]), "---.-");
        }
    }
    if (sensors & 2u) {
        snprintf(memory, sizeof(memory), "%04u", (s.pages[0] - (s.pages[1] < s.pages[0] ? s.pages[1] : s.pages[0])) >> 8);
    } else {
        snprintf(memory, sizeof(memory), "----");
    }
    if (devices != 0) {
        uint32_t later[2], earlier[2];

        speed_at(ms, devices, later);
        if (ms - 5000u >= 40000u) {
            speed_at(ms - 5000u, devices, earlier);
            later[0] = (later[0] + earlier[0]) / 2u;
            later[1] = (later[1] + earlier[1]) / 2u;
        }
        for (int way = 0; way < 2; way++) {
            snprintf(speed[way], sizeof(speed[way]), "%06u.%u", later[way] / 10u, later[way] % 10u);
        }
    } else {
        snprintf(speed[0], sizeof(speed[0]), "------.-");
        snprintf(speed[1], sizeof(speed[1]), "------.-");
    }
    snprintf(text, sizeof(text), "h|%06u|%s|%s|%s|%s|%s|%s|%s", (unsigned)(ms / 1000u), temps[0], temps[1], temps[2],
             temps[3], memory, speed[0], speed[1]);
    return text;
}

static const char *stamp(uint64_t unix_seconds) {
    static char text[96];
    time_t t = (time_t)unix_seconds;
    struct tm *tm = gmtime(&t);
    snprintf(text, sizeof(text), "%04d-%02d-%02d %02d:%02d:%02d", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
             tm->tm_hour, tm->tm_min, tm->tm_sec);
    return text;
}

static const char *name_of(const char *image) {
    size_t length;
    if (strncmp(image, "\\Device\\", 8) == 0) {
        image += 8;
    }
    length = strlen(image);
    return length > NS_GAME_NAME ? image + length - NS_GAME_NAME : image;
}

/*
 * The games.txt line of a program after `ticks` readings (the first at
 * 35 s). `sensors` is a mask of the sensors that work (bit 0
 * temperatures, 1 memory, 2 wired, 3 wireless).
 */
static void expect_line(char out[NS_GAME_LINE + 1], uint32_t number, uint32_t title, const char *image, uint32_t ticks,
                        unsigned sensors) {
    uint64_t sum[4] = {0, 0, 0, 0};
    uint32_t peak[4] = {0, 0, 0, 0};
    uint32_t mem_peak = 0, mem_total = 0;
    uint64_t rx = 0, tx = 0;
    sensors_t first, s;
    char name[NS_GAME_NAME + 1];
    char body[400];

    sensors_at(35000u, &first);
    sensors_at(35000u, &s);
    for (uint32_t k = 0; k < ticks; k++) {
        sensors_at(35000u + (uint64_t)k * 5000u, &s);
        for (int i = 0; i < 4; i++) {
            uint32_t degrees = s.smc[2 + i * 2] + (s.smc[1 + i * 2] >= 128 ? 1u : 0u);
            sum[i] += degrees;
            if (degrees > peak[i]) {
                peak[i] = degrees;
            }
        }
        uint32_t used = (s.pages[0] - (s.pages[1] < s.pages[0] ? s.pages[1] : s.pages[0])) >> 8;
        if (used > mem_peak) {
            mem_peak = used;
        }
        mem_total = s.pages[0] >> 8;
    }
    if (ticks > 0) {
        for (int device = 0; device < 2; device++) {
            if (sensors & (4u << device)) {
                rx += (s.net[device][0] - first.net[device][0]) >> 10;
                tx += (s.net[device][1] - first.net[device][1]) >> 10;
            }
        }
    }
    if (!(sensors & 1u)) {
        memset(sum, 0, sizeof(sum));
        memset(peak, 0, sizeof(peak));
    }
    if (!(sensors & 2u)) {
        mem_peak = mem_total = 0;
    }
    snprintf(name, sizeof(name), "%s", name_of(image));
    for (char *c = name; *c != 0; c++) {
        if (*c < ' ' || *c > '~' || *c == '|') {
            *c = '?';
        }
    }
    /* The start is when the program was loaded; the length runs from there to this write. */
    snprintf(body, sizeof(body),
             "G1|%06u|%08X|%s|%06u|R|%03u %03u|%03u %03u|%03u %03u|%03u %03u|%04u %04u|%09u|%09u|%s", number, title,
             con.clock_broken ? "0000-00-00 00:00:00" : stamp(con.unix_at_load), 30u + ticks * 5u,
             (unsigned)((sum[0] + ticks / 2) / (ticks ? ticks : 1)), peak[0],
             (unsigned)((sum[1] + ticks / 2) / (ticks ? ticks : 1)), peak[1],
             (unsigned)((sum[2] + ticks / 2) / (ticks ? ticks : 1)), peak[2],
             (unsigned)((sum[3] + ticks / 2) / (ticks ? ticks : 1)), peak[3], mem_peak, mem_total, (unsigned)rx,
             (unsigned)tx, name);
    snprintf(out, NS_GAME_LINE + 1, "%-158.158s\r\n", body);
}

static const char *games_line(uint32_t slot) {
    static char line[NS_GAME_LINE + 1];
    fake_file *file = file_find(NS_PATH_GAMES);
    line[0] = 0;
    if (file != NULL && file->size == NS_GAMES_SIZE) {
        memcpy(line, file->data + slot * NS_GAME_LINE, NS_GAME_LINE);
        line[NS_GAME_LINE] = 0;
    }
    return line;
}

static void check_line(uint32_t slot, const char *want, int source_line) {
    int same = strcmp(games_line(slot), want) == 0;
    CHECK(same);
    if (!same && g_fail < 60) {
        printf("     (from line %d) got  %s     want %s", source_line, games_line(slot), want);
    }
}

static int line_is_blank(uint32_t slot) {
    const char *line = games_line(slot);
    for (uint32_t i = 0; i < NS_GAME_LINE - 2; i++) {
        if (line[i] != ' ') {
            return 0;
        }
    }
    return line[NS_GAME_LINE - 2] == '\r' && line[NS_GAME_LINE - 1] == '\n';
}

/* `lines` lines of `width` bytes: printable text, then CR LF. */
static int well_formed(const char *path, uint32_t width, uint32_t lines) {
    fake_file *file = file_find(path);
    if (file == NULL || file->size != width * lines) {
        return 0;
    }
    for (uint32_t i = 0; i < file->size; i++) {
        uint32_t column = i % width;
        unsigned char c = file->data[i];
        if (column == width - 2 ? c != '\r' : column == width - 1 ? c != '\n' : (c < ' ' || c > '~')) {
            return 0;
        }
    }
    return 1;
}

static const char *now_text(uint32_t line) {
    static char text[NS_NOW_LINE + 1];
    fake_file *file = file_find(NS_PATH_NOW);
    text[0] = 0;
    if (file != NULL && file->size == NS_NOW_SIZE) {
        memcpy(text, file->data + line * NS_NOW_LINE, NS_NOW_LINE);
        text[NS_NOW_LINE] = 0;
        for (int i = NS_NOW_LINE - 1; i >= 0 && (text[i] == ' ' || text[i] == '\r' || text[i] == '\n'); i--) {
            text[i] = 0;
        }
    }
    return text;
}

static void check_now(uint32_t line, const char *want, int source_line) {
    int same = strcmp(now_text(line), want) == 0;
    CHECK(same);
    if (!same && g_fail < 60) {
        printf("     (from line %d) now.txt line %u: got  %s\n     want %s\n", source_line, line, now_text(line), want);
    }
}

static int file_is(const char *path, const char *text) {
    fake_file *file = file_find(path);
    return file != NULL && file->size == strlen(text) && memcmp(file->data, text, file->size) == 0;
}

static int file_has(const char *path, const char *text) {
    fake_file *file = file_find(path);
    size_t length = strlen(text);
    if (file == NULL || file->size < length) {
        return 0;
    }
    for (uint32_t i = 0; i + length <= file->size; i++) {
        if (memcmp(file->data + i, text, length) == 0) {
            return 1;
        }
    }
    return 0;
}

static int is_file(const journal_entry *entry, const char *path) {
    fake_file *file = file_find(path);
    return file != NULL && entry->file == (int)(file - con.files);
}

/*
 * The rules that must hold after any run at all:
 *  - nothing on the drive is touched in the first 30 seconds;
 *  - every file has its one fixed size;
 *  - after the start-up writes at 30 s nothing is written until 2:00,
 *    and from then on only at whole minutes, one write each, a minute
 *    apart: boot.txt at 2:00 (32 bytes in place), then either one
 *    160-byte line of games.txt in place or now.txt (5,600 bytes);
 *  - no file is made outside the plugin's folder (check_path, write_all).
 */
static void check_rules(void) {
    uint64_t last_write = 0;

    CHECK(con.file_calls == 0 || con.first_file_call_ms >= 30000u);
    CHECK(file_find(NS_PATH_BOOT) == NULL || file_size(NS_PATH_BOOT) == NS_BOOT_SIZE);
    CHECK(file_find(NS_PATH_LOG) == NULL || file_size(NS_PATH_LOG) == NS_LOG_SIZE);
    CHECK(file_find(NS_PATH_SENS) == NULL || file_size(NS_PATH_SENS) == NS_SENS_SIZE);
    CHECK(file_find(NS_PATH_GAMES) == NULL || file_size(NS_PATH_GAMES) == NS_GAMES_SIZE);
    CHECK(file_find(NS_PATH_NOW) == NULL || file_size(NS_PATH_NOW) == NS_NOW_SIZE);
    for (int i = 0; i < con.journal_count; i++) {
        const journal_entry *entry = &con.journal[i];
        int ok;

        if (entry->at_ms == 30000u) {
            continue;
        }
        ok = entry->at_ms >= 120000u && (entry->at_ms - 120000u) % 60000u == 0u &&
             (last_write == 0 || entry->at_ms - last_write >= 60000u);
        if (ok && entry->at_ms == 120000u) {
            ok = is_file(entry, NS_PATH_BOOT) && entry->length == NS_BOOT_SIZE;
        } else if (ok && minute_is_now(entry->at_ms)) {
            ok = is_file(entry, NS_PATH_NOW) && entry->offset == 0 && entry->length == NS_NOW_SIZE;
        } else if (ok) {
            ok = is_file(entry, NS_PATH_GAMES) && entry->kind == 'P' && entry->length == NS_GAME_LINE &&
                 entry->offset % NS_GAME_LINE == 0;
        }
        CHECK(ok);
        if (!ok && g_fail < 60) {
            printf("     write at %llu ms (the one before at %llu): kind %c, %u bytes at %u of %s\n",
                   (unsigned long long)entry->at_ms, (unsigned long long)last_write, entry->kind, entry->length,
                   entry->offset, con.files[entry->file].path);
        }
        last_write = entry->at_ms;
    }
}

static int journal_count_for(const char *path, char kind) {
    fake_file *file = file_find(path);
    int count = 0;
    for (int i = 0; i < con.journal_count; i++) {
        if (file != NULL && con.journal[i].file == (int)(file - con.files) && (kind == 0 || con.journal[i].kind == kind)) {
            count++;
        }
    }
    return count;
}

static uint32_t rng_state = 0x2468ACEu;
static uint32_t rng(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

#define HALO_ID 0x4D5307E6u

/* ---- tests ------------------------------------------------------------------------- */

static void test_sens_file(void) {
    ns_u8 line[NS_SENS_SIZE];
    ns_u32 trying, off, ok;

    ns_sens_format(line, 0, 0, 15);
    CHECK(memcmp(line, "NSSENS1 try=0 off=0 ok=F      \r\n", NS_SENS_SIZE) == 0);
    ns_sens_format(line, 3, 10, 1);
    CHECK(memcmp(line, "NSSENS1 try=3 off=A ok=1      \r\n", NS_SENS_SIZE) == 0);
    CHECK(ns_sens_parse(line, NS_SENS_SIZE, &trying, &off, &ok) == 0 && trying == 3 && off == 10 && ok == 1);
    CHECK(ns_sens_parse(line, NS_SENS_SIZE - 1, &trying, &off, &ok) == 1);
    for (uint32_t i = 0; i < NS_SENS_SIZE; i++) {
        for (int bit = 0; bit < 8; bit++) {
            ns_u8 copy[NS_SENS_SIZE];
            ns_u8 again[NS_SENS_SIZE];
            memcpy(copy, line, NS_SENS_SIZE);
            copy[i] ^= (ns_u8)(1u << bit);
            /* A changed byte is either refused or is itself a line the plugin could have written. */
            if (ns_sens_parse(copy, NS_SENS_SIZE, &trying, &off, &ok) == 0) {
                ns_sens_format(again, trying, off, ok);
                CHECK(memcmp(again, copy, NS_SENS_SIZE) == 0 && trying <= 4 && off <= 15 && ok <= 15);
            } else {
                g_pass++;
            }
        }
    }
}

/* The very first run, ten minutes of one game, then a second run. */
static void test_first_run(void) {
    char want[200];
    char line[NS_GAME_LINE + 1];
    sensors_t s;

    console_reset();
    game(HALO_ID, HALO);
    CHECK(run_until(600000u) == RAN_CUT);
    check_rules();
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000001  \r\n"));
    CHECK(file_is(NS_PATH_SENS, "NSSENS1 try=0 off=0 ok=F      \r\n"));
    CHECK(well_formed(NS_PATH_LOG, NS_LOG_LINE, NS_LOG_LINES));
    snprintf(want, sizeof(want), "#000001 %sZ NS stage2 ok off=0 img=%s", stamp(con.unix_at_load + 30), HALO);
    CHECK(file_has(NS_PATH_LOG, want));
    CHECK(well_formed(NS_PATH_GAMES, NS_GAME_LINE, NS_GAME_LINES));
    /* The line was last written at 9:00, with the 102 readings from 0:35 to 9:00. */
    CHECK(last_line_write(600000u) == 540000u && ticks_at(540000u) == 102u);
    expect_line(line, 1, HALO_ID, HALO, 102, 15);
    check_line(1, line, __LINE__);
    CHECK(strncmp(line, "G1|000001|4D5307E6|2026-12-26 21:03:01|000540|R|", 48) == 0);
    for (uint32_t slot = 0; slot < NS_GAME_LINES; slot++) {
        CHECK(slot == 1 || line_is_blank(slot));
    }

    /* now.txt was written at 4:00, 6:00 and last at 8:00. */
    CHECK(NS_NOW_SIZE == 5600u && file_size(NS_PATH_NOW) == 5600u);
    CHECK(well_formed(NS_PATH_NOW, NS_NOW_LINE, NS_NOW_LINES) && last_now_write(600000u) == 480000u);
    sensors_at(480000u, &s);
    snprintf(want, sizeof(want), "NSNOW1 #000001 %sZ run=480 s", stamp(con.unix_at_load + 480));
    check_now(0, want, __LINE__);
    check_now(1, "title=4D5307E6 record=1 session=000001", __LINE__);
    check_now(2, "img=" HALO, __LINE__);
    snprintf(want, sizeof(want), "temp cpu=%03u.%u gpu=%03u.%u ram=%03u.%u case=%03u.%u fan=%03u", s.smc[2],
             s.smc[1] * 10u / 256u, s.smc[4], s.smc[3] * 10u / 256u, s.smc[6], s.smc[5] * 10u / 256u, s.smc[8],
             s.smc[7] * 10u / 256u, s.smc[9]);
    check_now(3, want, __LINE__);
    snprintf(want, sizeof(want), "smc=%02X %02X %02X %02X %02X %02X %02X %02X %02X %02X 00 00 00 00 00 00", s.smc[0],
             s.smc[1], s.smc[2], s.smc[3], s.smc[4], s.smc[5], s.smc[6], s.smc[7], s.smc[8], s.smc[9]);
    check_now(4, want, __LINE__);
    snprintf(want, sizeof(want), "mem used=%04u total=0512 MB pages=%08X,%08X,%08X", (s.pages[0] - s.pages[1]) >> 8,
             s.pages[0], s.pages[1], s.pages[2]);
    check_now(5, want, __LINE__);
    snprintf(want, sizeof(want), "net wired rx=%09u tx=%09u kB wifi rx=%09u tx=%09u kB", (unsigned)(s.net[0][0] >> 10),
             (unsigned)(s.net[0][1] >> 10), (unsigned)(s.net[1][0] >> 10), (unsigned)(s.net[1][1] >> 10));
    check_now(6, want, __LINE__);
    check_now(7, "sensors off=0 games=1 next=000002", __LINE__);
    check_now(8, expect_speed(480000u, 3), __LINE__);
    check_now(8, "speed down=001467.7 up=000127.9 kB/s", __LINE__); /* 7,515,000 and 655,000 bytes in 5 s */

    /*
     * The last ten minutes: by 8:00 there were 90 readings, so 45 points,
     * the first at 0:40 and the last at 8:00, then blank lines.
     */
    check_now(9, "hist points=45 step=10 s oldest first", __LINE__);
    check_now(10, "h|000040|042.7|047.0|052.2|057.4|0278|001467.7|000127.9", __LINE__); /* worked out by hand */
    for (uint32_t point = 1; point <= 45u; point++) {
        check_now(9 + point, expect_point(30000u + point * 10000u, 15), __LINE__);
    }
    for (uint32_t blank = 55; blank < NS_NOW_LINES; blank++) {
        check_now(blank, "", __LINE__);
    }

    /*
     * Start-up: boot.txt, sens.txt five times, log.txt, a blank games.txt.
     * Then boot.txt at 2:00, the line at 3:00, 5:00, 7:00 and 9:00, now.txt at 4:00, 6:00 and 8:00.
     */
    CHECK(journal_count_for(NS_PATH_SENS, 0) == 5);
    CHECK(journal_count_for(NS_PATH_BOOT, 0) == 2);
    CHECK(journal_count_for(NS_PATH_GAMES, 'A') == 1 && journal_count_for(NS_PATH_GAMES, 'P') == 4);
    CHECK(journal_count_for(NS_PATH_NOW, 'A') == 1 && journal_count_for(NS_PATH_NOW, 'P') == 2);
    CHECK(con.journal_count == 5 + 2 + 1 + 1 + 4 + 3);
    for (unsigned sensor = 1; sensor <= NS_SENSOR_COUNT; sensor++) {
        CHECK(con.sensor_calls[sensor] == 1 + (600 - 35) / 5); /* the first call, then every reading */
    }

    /* A second run: nothing new is tried, no file is made, and it takes the next line. */
    game(HALO_ID, HALO);
    CHECK(run_until(200000u) == RAN_CUT);
    check_rules();
    CHECK(journal_count_for(NS_PATH_SENS, 0) == 0 && journal_count_for(NS_PATH_GAMES, 'A') == 0);
    CHECK(con.journal_count == 4); /* boot.txt, the log line, boot.txt at 2:00, the line at 3:00 */
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000002  \r\n"));
    check_line(1, line, __LINE__);
    expect_line(line, 2, HALO_ID, HALO, 30, 15);
    check_line(2, line, __LINE__);
    CHECK(strncmp(line, "G1|000002|4D5307E6|2026-12-26 21:03:01|000180|R|", 48) == 0);
}

/* A 45-minute game: the line is rewritten in its own place every second minute, now.txt in the minutes between. */
static void test_long_game(void) {
    char line[NS_GAME_LINE + 1];
    char want[200];
    fake_file *games;
    int line_writes = 0;

    console_reset();
    game(HALO_ID, HALO);
    /* Closed at 14:30: the line is from 13:00, because 14:00 was now.txt's turn. */
    CHECK(run_until(870000u) == RAN_CUT);
    check_rules();
    CHECK(last_line_write(870000u) == 780000u && last_now_write(870000u) == 840000u);
    expect_line(line, 1, HALO_ID, HALO, ticks_at(780000u), 15);
    check_line(1, line, __LINE__);
    snprintf(want, sizeof(want), "NSNOW1 #000001 %sZ run=840 s", stamp(con.unix_at_load + 840));
    check_now(0, want, __LINE__);
    check_now(8, expect_speed(840000u, 3), __LINE__);

    game(HALO_ID, HALO);
    CHECK(run_until(45u * 60000u + 7000u) == RAN_CUT);
    check_rules();
    check_line(1, line, __LINE__); /* the run before is still there */
    expect_line(line, 2, HALO_ID, HALO, ticks_at(45u * 60000u), 15);
    check_line(2, line, __LINE__);
    CHECK(strstr(line, "|002700|R|") != NULL);
    for (uint32_t slot = 0; slot < NS_GAME_LINES; slot++) {
        CHECK(slot == 1 || slot == 2 || line_is_blank(slot));
    }
    games = file_find(NS_PATH_GAMES);
    for (int i = 0; i < con.journal_count; i++) {
        const journal_entry *entry = &con.journal[i];
        if (entry->file == (int)(games - con.files)) {
            line_writes++;
            CHECK(entry->kind == 'P' && entry->offset == 2 * NS_GAME_LINE && entry->length == NS_GAME_LINE);
        }
    }
    /* Minutes 3 to 45 are 43 writes: the 22 odd minutes are the line, the 21 even ones now.txt. */
    CHECK(line_writes == 22 && journal_count_for(NS_PATH_NOW, 'P') == 21 && journal_count_for(NS_PATH_NOW, 'A') == 0);
    CHECK(journal_count_for(NS_PATH_BOOT, 0) == 2 && con.journal_count == 2 + 1 + 43);
    check_now(1, "title=4D5307E6 record=1 session=000002", __LINE__);
    check_now(7, "sensors off=0 games=1 next=000003", __LINE__);
    /* The ten minutes before 44:00, when now.txt was last written: 60 points, 34:10 to 44:00. */
    check_now(9, "hist points=60 step=10 s oldest first", __LINE__);
    for (uint32_t point = 0; point < 60u; point++) {
        check_now(10 + point, expect_point(2640000u - (59u - point) * 10000u, 15), __LINE__);
    }
    CHECK(strncmp(now_text(10), "h|002050|", 9) == 0 && strncmp(now_text(69), "h|002640|", 9) == 0);
}

/* Short runs leave no line; dashboards never get one; odd names are made safe. */
static void test_what_gets_a_line(void) {
    char line[NS_GAME_LINE + 1];

    console_reset();
    game(0x11111111u, HALO);
    CHECK(run_until(179000u) == RAN_CUT); /* closed just before 3:00 */
    check_rules();
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000001  \r\n"));
    for (uint32_t slot = 0; slot < NS_GAME_LINES; slot++) {
        CHECK(line_is_blank(slot));
    }
    game(0x22222222u, HALO);
    CHECK(run_until(181000u) == RAN_CUT); /* closed just after */
    check_rules();
    expect_line(line, 1, 0x22222222u, HALO, 30, 15);
    check_line(1, line, __LINE__);

    /* The official dashboard, and Aurora by name: never a line, but now.txt is still kept. */
    game(NS_TITLE_DASHBOARD, "\\Device\\Flash\\dash.xex");
    CHECK(run_until(900000u) == RAN_CUT);
    check_rules();
    check_now(1, "title=FFFE07D1 record=0 session=000000", __LINE__);
    game(0xFFFF0055u, "\\Device\\Harddisk0\\Partition1\\Aurora\\AURORA.XEX");
    CHECK(run_until(900000u) == RAN_CUT);
    check_rules();
    check_now(1, "title=FFFF0055 record=0 session=000000", __LINE__);
    check_now(7, "sensors off=0 games=1 next=000002", __LINE__);
    check_line(1, line, __LINE__);
    for (uint32_t slot = 2; slot < NS_GAME_LINES; slot++) {
        CHECK(line_is_blank(slot));
    }
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000004  \r\n"));

    /* No title id: recorded by its path. Odd characters become '?'; a long path keeps its end. */
    game(0, "\\Device\\Usb0\\homebrew\\one.xex");
    CHECK(run_until(200000u) == RAN_CUT);
    expect_line(line, 2, 0, "\\Device\\Usb0\\homebrew\\one.xex", 30, 15);
    check_line(2, line, __LINE__);
    game(0x44444444u, "\\Device\\Cdrom0\\de|fault\x01.xex");
    CHECK(run_until(200000u) == RAN_CUT);
    expect_line(line, 3, 0x44444444u, "\\Device\\Cdrom0\\de?fault?.xex", 30, 15);
    check_line(3, line, __LINE__);
    CHECK(strstr(line, "|Cdrom0\\de?fault?.xex ") != NULL);
    game(0x55555555u, FORZA);
    CHECK(run_until(200000u) == RAN_CUT);
    check_rules();
    expect_line(line, 4, 0x55555555u, FORZA, 30, 15);
    check_line(4, line, __LINE__);
    CHECK(strstr(line, "|port 4 (disc 2)\\a very long folder name\\game.xex\r\n") != NULL);
}

/* More sessions than the file holds: it keeps the last 200 and stays the same size. */
static void test_ring(void) {
    char number[40];

    console_reset();
    for (uint32_t i = 0; i < 450u; i++) {
        game(0x10000000u + i, HALO);
        CHECK(run_until(181000u) == RAN_CUT);
        check_rules();
    }
    CHECK(well_formed(NS_PATH_GAMES, NS_GAME_LINE, NS_GAME_LINES));
    for (uint32_t session = 251; session <= 450; session++) {
        snprintf(number, sizeof(number), "G1|%06u|%08X|", session, 0x10000000u + session - 1u);
        CHECK(strncmp(games_line(session % NS_GAME_LINES), number, strlen(number)) == 0);
    }
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000450  \r\n"));

    /* The next run reads the highest number back. */
    game(0xABCDEF01u, HALO);
    CHECK(run_until(250000u) == RAN_CUT);
    check_rules();
    CHECK(strncmp(games_line(451 % NS_GAME_LINES), "G1|000451|ABCDEF01|", 19) == 0);
    CHECK(strncmp(games_line(450 % NS_GAME_LINES), "G1|000450|", 10) == 0);
    check_now(1, "title=ABCDEF01 record=1 session=000451", __LINE__);
    check_now(7, "sensors off=0 games=1 next=000452", __LINE__);
}

static void test_no_drive_off_and_guard(void) {
    console_reset();
    game(HALO_ID, HALO);
    con.drive_present = 0;
    CHECK(run_until(600000u) == NS_RUN_NO_DRIVE && con.now_ms == 30000u);
    CHECK(con.file_calls == 1 && con.journal_count == 0);
    for (unsigned sensor = 1; sensor <= NS_SENSOR_COUNT; sensor++) {
        CHECK(con.sensor_calls[sensor] == 0);
    }

    console_reset();
    game(HALO_ID, HALO);
    con.folder_exists = 1;
    file_put(NS_PATH_OFF, "", 0);
    CHECK(run_until(600000u) == NS_RUN_OFF && con.journal_count == 0 && con.sensor_calls[1] == 0);
    file_delete(NS_PATH_OFF);

    /* Two runs that never reach two minutes, then nothing at all. */
    CHECK(run_until(60000u) == RAN_CUT && file_is(NS_PATH_BOOT, "NSBOOT1 fails=1 boots=000001  \r\n"));
    CHECK(run_until(120000u) == RAN_CUT && file_is(NS_PATH_BOOT, "NSBOOT1 fails=2 boots=000002  \r\n"));
    for (int attempt = 0; attempt < 3; attempt++) {
        CHECK(run_until(600000u) == NS_RUN_GUARD && con.now_ms == 30000u && con.journal_count == 0);
        for (unsigned sensor = 1; sensor <= NS_SENSOR_COUNT; sensor++) {
            CHECK(con.sensor_calls[sensor] == 0);
        }
    }
    file_delete(NS_PATH_BOOT);
    CHECK(run_until(600000u) == RAN_CUT && file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000001  \r\n"));
    check_rules();

    /* The count is cleared at two minutes exactly: a run that gets there is a good one. */
    console_reset();
    game(HALO_ID, HALO);
    CHECK(run_until(120000u) == RAN_CUT && file_is(NS_PATH_BOOT, "NSBOOT1 fails=1 boots=000001  \r\n"));
    check_rules();
    CHECK(run_until(121000u) == RAN_CUT && file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000002  \r\n"));
    check_rules();
    /* A short run, then a good one, then a short one: never two failures in a row, so it keeps going. */
    CHECK(run_until(60000u) == RAN_CUT && file_is(NS_PATH_BOOT, "NSBOOT1 fails=1 boots=000003  \r\n"));
    CHECK(run_until(200000u) == RAN_CUT && file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000004  \r\n"));
    CHECK(run_until(60000u) == RAN_CUT && file_is(NS_PATH_BOOT, "NSBOOT1 fails=1 boots=000005  \r\n"));
    CHECK(run_until(200000u) == RAN_CUT && file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000006  \r\n"));
}

/* Network speed: none when a counter has gone backwards since the reading before. */
static void speed_run(uint64_t restart_ms, uint64_t cut_ms) {
    console_reset();
    game(HALO_ID, HALO);
    con.net_restart_ms = restart_ms;
    CHECK(run_until(cut_ms) == RAN_CUT);
    check_rules();
}

static void test_speed(void) {
    speed_run(0, 241000u);
    check_now(8, expect_speed(240000u, 3), __LINE__);
    check_now(8, "speed down=001467.7 up=000127.9 kB/s", __LINE__); /* 7,515,000 and 655,000 bytes in 5 s */

    /* The counters start again from zero at 239 s: the reading at 240 s has no speed. */
    speed_run(239000u, 241000u);
    check_now(8, "speed none", __LINE__);
    CHECK(strncmp(now_text(6), "net wired rx=000001464 tx=000000126 kB", 38) == 0); /* one second's worth: 1,500,000 and 130,000 bytes */
    /* Started again earlier than the reading before: the speed is back. */
    speed_run(104000u, 241000u);
    check_now(8, "speed down=001467.7 up=000127.9 kB/s", __LINE__);
}

/* Sensors that report failure, and sensors whose call never comes back. */
static void test_sensors(void) {
    char want[NS_GAME_LINE + 1];

    for (unsigned fail = 1; fail <= 15u; fail++) {
        console_reset();
        game(HALO_ID, HALO);
        con.sensor_fail = fail;
        CHECK(run_until(700000u) == RAN_CUT);
        check_rules();
        expect_line(want, 1, HALO_ID, HALO, ticks_at(660000u), 15u & ~fail);
        check_line(1, want, __LINE__);
        CHECK((strcmp(now_text(3), "temp none") == 0) == ((fail & 1u) != 0));
        CHECK((strcmp(now_text(4), "smc=none") == 0) == ((fail & 1u) != 0));
        CHECK((strcmp(now_text(5), "mem none") == 0) == ((fail & 2u) != 0));
        CHECK((strstr(now_text(6), "wired none") != NULL) == ((fail & 4u) != 0));
        CHECK((strstr(now_text(6), "wifi none") != NULL) == ((fail & 8u) != 0));
        check_now(8, expect_speed(600000u, 3u & ~(fail >> 2)), __LINE__);
        /* now.txt is from 10:00: 57 points, and a sensor that fails leaves dashes. */
        check_now(9, "hist points=57 step=10 s oldest first", __LINE__);
        check_now(66, expect_point(600000u, 15u & ~fail), __LINE__);
        check_now(40, expect_point(340000u, 15u & ~fail), __LINE__);
        CHECK((strstr(now_text(66), "|---.-|---.-|---.-|---.-|") != NULL) == ((fail & 1u) != 0));
        CHECK((strstr(now_text(66), "|----|") != NULL) == ((fail & 2u) != 0));
        CHECK((strstr(now_text(66), "|------.-|------.-") != NULL) == ((fail & 12u) == 12u));
        /* A sensor that answers "failed" is still alive: it is not switched off. */
        CHECK(file_is(NS_PATH_SENS, "NSSENS1 try=0 off=0 ok=F      \r\n"));
    }

    /* No clock, no title id, no program name: nothing to record, nothing breaks. */
    console_reset();
    game(HALO_ID, HALO);
    con.clock_broken = con.title_broken = con.image_broken = 1;
    CHECK(run_until(600000u) == RAN_CUT);
    check_rules();
    check_now(0, "NSNOW1 #000001 0000-00-00 00:00:00Z run=480 s", __LINE__);
    check_now(1, "title=00000000 record=0 session=000000", __LINE__);
    check_now(2, "img=", __LINE__);
    CHECK(line_is_blank(1));
    /* No clock but a name: a line with no date. */
    console_reset();
    game(HALO_ID, HALO);
    con.clock_broken = 1;
    CHECK(run_until(200000u) == RAN_CUT);
    expect_line(want, 1, HALO_ID, HALO, 30, 15);
    check_line(1, want, __LINE__);
    CHECK(strncmp(want, "G1|000001|4D5307E6|0000-00-00 00:00:00|000180|R|", 48) == 0);

    /* The temperature call takes the console down the first time it is made. */
    console_reset();
    game(HALO_ID, HALO);
    con.sensor_kill = NS_SENSOR_TEMPS;
    CHECK(run_until(600000u) == RAN_DIED && con.now_ms == 30000u);
    CHECK(file_is(NS_PATH_SENS, "NSSENS1 try=1 off=0 ok=0      \r\n"));
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=1 boots=000001  \r\n"));
    /* Next run: that sensor is off and never called again; the rest work. */
    CHECK(run_until(600000u) == RAN_CUT);
    check_rules();
    CHECK(con.sensor_calls[NS_SENSOR_TEMPS] == 0 && con.sensor_calls[NS_SENSOR_MEMORY] > 100);
    CHECK(file_is(NS_PATH_SENS, "NSSENS1 try=0 off=1 ok=E      \r\n"));
    CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000002  \r\n"));
    CHECK(file_has(NS_PATH_LOG, "Z NS stage2 ok off=1 img="));
    CHECK(strcmp(now_text(3), "temp none") == 0 && strncmp(now_text(5), "mem used=", 9) == 0);
    check_now(7, "sensors off=1 games=1 next=000002", __LINE__);
    expect_line(want, 1, HALO_ID, HALO, ticks_at(540000u), 14);
    check_line(1, want, __LINE__);
    CHECK(run_until(600000u) == RAN_CUT && con.sensor_calls[NS_SENSOR_TEMPS] == 0);
    CHECK(journal_count_for(NS_PATH_SENS, 0) == 0);

    /* Each of the others in turn, on a console where the one before it also dies. */
    console_reset();
    game(HALO_ID, HALO);
    con.sensor_kill = NS_SENSOR_MEMORY;
    CHECK(run_until(600000u) == RAN_DIED);
    CHECK(file_is(NS_PATH_SENS, "NSSENS1 try=2 off=0 ok=1      \r\n"));
    con.sensor_kill = NS_SENSOR_WIRED;
    CHECK(run_until(600000u) == RAN_DIED);
    CHECK(file_is(NS_PATH_SENS, "NSSENS1 try=3 off=2 ok=1      \r\n"));
    /* Two failed starts in a row: the boot guard now stops everything. */
    CHECK(run_until(600000u) == NS_RUN_GUARD && con.sensor_calls[NS_SENSOR_WIFI] == 0);
    file_delete(NS_PATH_BOOT);
    con.sensor_kill = NS_SENSOR_WIFI;
    CHECK(run_until(600000u) == RAN_DIED);
    CHECK(file_is(NS_PATH_SENS, "NSSENS1 try=4 off=6 ok=1      \r\n"));
    con.sensor_kill = 0;
    CHECK(run_until(600000u) == RAN_CUT);
    check_rules();
    CHECK(file_is(NS_PATH_SENS, "NSSENS1 try=0 off=E ok=1      \r\n"));
    CHECK(con.sensor_calls[NS_SENSOR_TEMPS] > 100 && con.sensor_calls[NS_SENSOR_MEMORY] == 0 &&
          con.sensor_calls[NS_SENSOR_WIRED] == 0 && con.sensor_calls[NS_SENSOR_WIFI] == 0);
    check_now(6, "net wired none wifi none", __LINE__);
    check_now(8, "speed none", __LINE__);

    /* Deleting sens.txt has every sensor tried again. */
    file_delete(NS_PATH_SENS);
    CHECK(run_until(600000u) == RAN_CUT && file_is(NS_PATH_SENS, "NSSENS1 try=0 off=0 ok=F      \r\n"));

    /* sens.txt cannot be written: untried sensors are left alone this time. */
    console_reset();
    game(HALO_ID, HALO);
    con.fail_write = NS_PATH_SENS;
    CHECK(run_until(600000u) == RAN_CUT);
    check_rules();
    for (unsigned sensor = 1; sensor <= NS_SENSOR_COUNT; sensor++) {
        CHECK(con.sensor_calls[sensor] == 0);
    }
    check_now(7, "sensors off=F games=1 next=000002", __LINE__);

    /* Memory counted in 64 KB pages, and a count that makes no sense. */
    console_reset();
    game(HALO_ID, HALO);
    con.page_mode = 1;
    CHECK(run_until(250000u) == RAN_CUT);
    CHECK(strncmp(now_text(5), "mem used=0", 10) == 0 && strstr(now_text(5), " total=0512 MB pages=00002000,") != NULL);
    con.page_mode = 2;
    CHECK(run_until(250000u) == RAN_CUT && strcmp(now_text(5), "mem none") == 0);

    /* The wired counter starts again in the middle of a game. */
    console_reset();
    game(HALO_ID, HALO);
    con.net_reset_at_ms = 300000u;
    CHECK(run_until(700000u) == RAN_CUT);
    check_rules();
    {
        /* As of 11:00. Wired counts from the restart (300 s to 660 s), wireless from the first reading (35 s to 660 s). */
        unsigned rx = (unsigned)((360000ull * 1500u) >> 10) + (unsigned)((625000ull * 3u) >> 10);
        char field[32];
        snprintf(field, sizeof(field), "|%09u|", rx);
        CHECK(strstr(games_line(1), field) != NULL);
    }
}

static void test_damaged_files(void) {
    static unsigned char rubbish[MAX_FILE_SIZE];
    static const uint32_t sizes[] = {0, 1, 159, 160, 31999, 32001, 39000};
    char want[NS_GAME_LINE + 1];

    for (uint32_t i = 0; i < sizeof(rubbish); i++) {
        rubbish[i] = (unsigned char)(i * 131u + 17u);
    }
    /* games.txt of the wrong size is replaced by a blank one; so is now.txt when its turn comes. */
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        console_reset();
        game(HALO_ID, HALO);
        con.folder_exists = 1;
        file_put(NS_PATH_GAMES, rubbish, sizes[i]);
        file_put(NS_PATH_NOW, rubbish, sizes[i] % 2000u);
        file_put(NS_PATH_SENS, rubbish, sizes[i] % 77u);
        CHECK(run_until(300000u) == RAN_CUT);
        check_rules();
        CHECK(well_formed(NS_PATH_GAMES, NS_GAME_LINE, NS_GAME_LINES) && well_formed(NS_PATH_NOW, NS_NOW_LINE, NS_NOW_LINES));
        expect_line(want, 1, HALO_ID, HALO, 30, 15);
        check_line(1, want, __LINE__);
        CHECK(file_is(NS_PATH_SENS, "NSSENS1 try=0 off=0 ok=F      \r\n"));
    }

    /* now.txt as the build before this one left it (720 bytes) is replaced by one of the new size. */
    console_reset();
    game(HALO_ID, HALO);
    con.folder_exists = 1;
    file_put(NS_PATH_NOW, rubbish, 720u);
    CHECK(run_until(300000u) == RAN_CUT);
    check_rules();
    CHECK(file_size(NS_PATH_NOW) == 5600u && well_formed(NS_PATH_NOW, NS_NOW_LINE, NS_NOW_LINES));
    CHECK(journal_count_for(NS_PATH_NOW, 'A') == 1 && journal_count_for(NS_PATH_NOW, 'P') == 0);
    check_now(9, "hist points=21 step=10 s oldest first", __LINE__);

    /* The right size but rubbish: one line is changed, the rest is left as it was. */
    console_reset();
    game(HALO_ID, HALO);
    con.folder_exists = 1;
    file_put(NS_PATH_GAMES, rubbish, NS_GAMES_SIZE);
    CHECK(run_until(300000u) == RAN_CUT);
    check_rules();
    expect_line(want, 1, HALO_ID, HALO, 30, 15);
    check_line(1, want, __LINE__);
    {
        fake_file *games = file_find(NS_PATH_GAMES);
        CHECK(memcmp(games->data, rubbish, NS_GAME_LINE) == 0);
        CHECK(memcmp(games->data + 2 * NS_GAME_LINE, rubbish + 2 * NS_GAME_LINE, NS_GAMES_SIZE - 2 * NS_GAME_LINE) == 0);
    }

    /* Lines that look right but sit in the wrong place or carry bad numbers are ignored. */
    console_reset();
    game(HALO_ID, HALO);
    con.folder_exists = 1;
    {
        static char file[NS_GAMES_SIZE + 1];
        char line[NS_GAME_LINE + 1];
        for (uint32_t slot = 0; slot < NS_GAME_LINES; slot++) {
            memset(file + slot * NS_GAME_LINE, ' ', NS_GAME_LINE - 2);
            memcpy(file + slot * NS_GAME_LINE + NS_GAME_LINE - 2, "\r\n", 2);
        }
        expect_line(line, 37, 0xAAAAAAAAu, HALO, 24, 15);
        memcpy(file + 37 * NS_GAME_LINE, line, NS_GAME_LINE);
        expect_line(line, 999, 0xBBBBBBBBu, HALO, 24, 15);
        memcpy(file + 5 * NS_GAME_LINE, line, NS_GAME_LINE); /* 999 does not belong in line 5 */
        memcpy(file + 6 * NS_GAME_LINE, "G1|00x006|", 10);
        file_put(NS_PATH_GAMES, file, NS_GAMES_SIZE);
    }
    CHECK(run_until(250000u) == RAN_CUT);
    check_rules();
    expect_line(want, 38, HALO_ID, HALO, 30, 15);
    check_line(38, want, __LINE__);
    CHECK(strncmp(games_line(37), "G1|000037|AAAAAAAA|", 19) == 0 && strncmp(games_line(5), "G1|000999|BBBBBBBB|", 19) == 0);
    check_now(7, "sensors off=0 games=1 next=000039", __LINE__);

    /* boot.txt damaged: counted as no failed starts, as in stage 1. */
    console_reset();
    game(HALO_ID, HALO);
    con.folder_exists = 1;
    file_put(NS_PATH_BOOT, rubbish, 32);
    CHECK(run_until(300000u) == RAN_CUT && file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000001  \r\n"));
}

static void test_failed_writes(void) {
    static const char *paths[] = {NS_PATH_LOG, NS_PATH_GAMES, NS_PATH_NOW};

    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        console_reset();
        game(HALO_ID, HALO);
        con.fail_write = paths[i];
        CHECK(run_until(600000u) == RAN_CUT);
        check_rules();
        CHECK(file_is(NS_PATH_BOOT, "NSBOOT1 fails=0 boots=000001  \r\n"));
        CHECK((file_find(NS_PATH_LOG) == NULL) == (i == 0));
        CHECK((file_find(NS_PATH_GAMES) == NULL) == (i == 1));
        CHECK((file_find(NS_PATH_NOW) == NULL) == (i == 2));
        CHECK(i == 1 || strncmp(games_line(1), "G1|000001|4D5307E6|", 19) == 0);
    }
    /* boot.txt cannot be written: no guard, so nothing else is done. */
    console_reset();
    game(HALO_ID, HALO);
    con.fail_write = NS_PATH_BOOT;
    CHECK(run_until(600000u) == NS_RUN_GUARD_WRITE && con.journal_count == 0 && con.sensor_calls[1] == 0);

    /* The drive stops taking writes, then comes back. */
    console_reset();
    game(HALO_ID, HALO);
    CHECK(run_until(300000u) == RAN_CUT);
    con.fail_all_writes = 1;
    CHECK(run_until(900000u) == NS_RUN_GUARD_WRITE);
    con.fail_all_writes = 0;
    CHECK(run_until(900000u) == RAN_CUT);
    check_rules();
    CHECK(strncmp(games_line(2), "G1|000002|4D5307E6|", 19) == 0);
}

/* Many runs with random programs, failures and endings: only the rules are checked. */
static void test_random(void) {
    static const char *images[] = {AURORA, HALO, FORZA, "", "x", "\\", "\\a", "\\\\", "\\Device\\Flash\\dash.xex",
                                   "\\Device\\Harddisk0\\Partition1\\Aurora\\default.xex", "game:\\default.xex",
                                   "\\Device\\Usb0\\G|ame\x7f\x01\\a.xex"};
    static const uint32_t titles[] = {0, 0xFFFF0055u, NS_TITLE_DASHBOARD, HALO_ID, 0x41560817u, 0xFFFFFFFFu};
    char long_image[300];

    memset(long_image, 'L', sizeof(long_image) - 1);
    long_image[0] = '\\';
    long_image[100] = '\\';
    long_image[sizeof(long_image) - 1] = 0;
    console_reset();
    for (int run = 0; run < 1500; run++) {
        uint64_t length = 20000u + rng() % 3000000u;
        const char *image = rng() % 9u == 0 ? long_image : images[rng() % (sizeof(images) / sizeof(images[0]))];

        game(titles[rng() % (sizeof(titles) / sizeof(titles[0]))], image);
        con.sensor_fail = rng() % 4u == 0 ? rng() % 16u : 0u;
        con.sensor_kill = rng() % 40u == 0 ? 1u + rng() % 4u : 0u;
        con.clock_broken = rng() % 10u == 0;
        con.title_broken = rng() % 15u == 0;
        con.image_broken = rng() % 15u == 0;
        con.page_mode = (int)(rng() % 3u);
        con.net_reset_at_ms = rng() % 5u == 0 ? rng() % 2000000u : 0u;
        con.fail_all_writes = rng() % 25u == 0;
        con.fail_write = rng() % 12u == 0 ? NS_PATH_GAMES : rng() % 12u == 0 ? NS_PATH_NOW : NULL;
        if (rng() % 30u == 0) {
            file_delete(NS_PATH_BOOT);
        }
        if (rng() % 30u == 0) {
            file_delete(NS_PATH_SENS);
        }
        if (rng() % 50u == 0) {
            fake_file *games = file_find(NS_PATH_GAMES);
            if (games != NULL) {
                games->data[rng() % NS_GAMES_SIZE] ^= (unsigned char)(1u + rng() % 255u);
            }
        }
        (void)run_until(length);
        check_rules();
        CHECK(file_find(NS_PATH_NOW) == NULL || well_formed(NS_PATH_NOW, NS_NOW_LINE, NS_NOW_LINES));
        CHECK(file_find(NS_PATH_LOG) == NULL || well_formed(NS_PATH_LOG, NS_LOG_LINE, NS_LOG_LINES));
        for (int i = 0; i < MAX_FILES; i++) {
            /* Nothing but the five files of the plugin's own folder was ever made. */
            CHECK(!con.files[i].exists || strncmp(con.files[i].path, NS_DIR "\\", strlen(NS_DIR) + 1) == 0);
        }
    }
}

int main(void) {
    test_sens_file();
    test_first_run();
    test_long_game();
    test_what_gets_a_line();
    test_ring();
    test_no_drive_off_and_guard();
    test_speed();
    test_sensors();
    test_damaged_files();
    test_failed_writes();
    test_random();
    printf("stage 2 host tests: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
