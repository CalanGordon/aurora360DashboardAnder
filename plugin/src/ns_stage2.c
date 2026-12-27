/*
 * Nightsilk Stats - stage 2 logic. See ns_stage2.h.
 *
 * Rules kept here: 32-bit integer maths only, no library calls, and no
 * memory but the static data below and the thread's stack. Every sensor
 * or file call that fails is skipped; nothing here can stop the loop.
 *
 * The recorder is loaded into one game and lives only as long as that
 * game runs, so one run of this thread is one session. Nothing says when
 * the game closes: the thread just stops. What is on the drive is
 * therefore whatever was last written.
 *
 * Writing to the drive, by time since the game was loaded:
 *   0:30            boot.txt and one line of log.txt; the first time only,
 *                   also sens.txt and a blank games.txt
 *   2:00            boot.txt: this start was good
 *   3:00, 5:00 ...  the game's 160-byte line in games.txt
 *   4:00, 6:00 ...  now.txt (5,600 bytes): the latest reading and the
 *                   last ten minutes, one point every 10 seconds
 * So after the start there is one write a minute at most. The ten minutes
 * are kept in memory; only every second minute do they go to the drive. A file is only
 * ever overwritten in place at the size it already has, or replaced whole
 * at its one fixed size, so none of them can grow.
 */
#include "ns_stage2.h"
#include "ns_platform.h"
#include "ns_text.h"

#define NS_IMAGE_MAX 256u

/* The first write of the loop is at two minutes after loading; then one a minute. */
#define NS_SLOT_FIRST ((NS_GOOD_AFTER_MS - NS_START_DELAY_MS) / NS_TICK_MS)
/* Those writes take turns: the game's line at 3:00, now.txt at 4:00, and so on. */

/* One point of the last ten minutes. */
typedef struct ns_point {
    ns_u32 seconds;             /* since the game was loaded */
    ns_u32 have;                /* bit 0 temperatures, 1 memory, 2 network speed */
    ns_u32 temp[4];             /* tenths of a degree C */
    ns_u32 mem_used_mb;
    ns_u32 speed[2];            /* received, sent: tenths of a kB per second */
} ns_point;

typedef struct ns_reading {
    ns_u32 have;                /* bit (sensor - 1) set: it answered this time */
    ns_u8 smc[16];
    ns_u32 degrees[4];          /* whole degrees C, rounded */
    ns_u32 tenths[4];
    ns_u32 pages[3];            /* total, free for the title, free for the system */
    ns_u32 mem_total_mb;
    ns_u32 mem_used_mb;
    ns_u32 net[2][2][2];        /* device, received or sent, high or low half */
    ns_u32 title;
    ns_u32 unix_time;
    int have_time;
} ns_reading;

typedef struct ns_session {
    int numbered;               /* has a line in games.txt */
    ns_u32 number;
    ns_u32 title;
    char image[NS_IMAGE_MAX];
    ns_u32 start;               /* when the game was loaded */
    int have_start;
    ns_u32 ticks;
    ns_u32 temp_sum[4];
    ns_u32 temp_peak[4];
    ns_u32 temp_count;
    ns_u32 mem_peak_mb;
    ns_u32 mem_total_mb;
    int net_based[2];
    ns_u32 net_base[2][2][2];
    ns_u32 net_kb[2][2];
} ns_session;

static struct {
    ns_u32 boots;
    ns_u32 tick;
    ns_u32 sensors_off;         /* bits, as in sens.txt */

    ns_reading now;
    ns_session session;
    int record;                 /* the program is a game: it gets a line */

    /* Network speed: the counters of the reading before, and what they gained since. */
    ns_u32 before_have;
    ns_u32 before_net[2][2][2];
    int have_speed;
    ns_u32 speed_tenths[2];     /* received, sent: tenths of a kB per second */

    /* The last ten minutes: a ring of points, and the speeds since the last point. */
    ns_point hist[NS_HIST_POINTS];
    ns_u32 hist_next;
    ns_u32 hist_count;
    ns_u32 speed_sum[2];
    ns_u32 speed_count;

    int games_ok;
    ns_u32 next_number;
} st;

/* Whole files are built here before they are written. */
static ns_u8 ns_games_file[NS_GAMES_SIZE + 1u];
static ns_u8 ns_now_file[NS_NOW_SIZE];

/* ---- small helpers --------------------------------------------------------- */

static void zero(void *memory, ns_u32 size) {
    ns_u8 *bytes = (ns_u8 *)memory;
    ns_u32 index;

    for (index = 0; index < size; index++) {
        bytes[index] = 0;
    }
}

static ns_u32 text_length(const char *text) {
    ns_u32 length = 0;

    while (text[length] != 0) {
        length++;
    }
    return length;
}

static void text_copy(char *to, const char *from, ns_u32 capacity) {
    ns_u32 index = 0;

    while (index + 1u < capacity && from[index] != 0) {
        to[index] = from[index];
        index++;
    }
    to[index] = 0;
}

static char lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int is_digit(ns_u8 c) {
    return c >= (ns_u8)'0' && c <= (ns_u8)'9';
}

static int hex_value(ns_u8 c, ns_u32 *value) {
    if (is_digit(c)) {
        *value = (ns_u32)(c - (ns_u8)'0');
        return 0;
    }
    if (c >= (ns_u8)'A' && c <= (ns_u8)'F') {
        *value = (ns_u32)(c - (ns_u8)'A') + 10u;
        return 0;
    }
    return 1;
}

static int read_number(const ns_u8 *text, ns_u32 digits, ns_u32 *value) {
    ns_u32 result = 0;
    ns_u32 index;

    for (index = 0; index < digits; index++) {
        if (!is_digit(text[index])) {
            return 1;
        }
        result = result * 10u + (ns_u32)(text[index] - (ns_u8)'0');
    }
    *value = result;
    return 0;
}

static ns_u32 at_most(ns_u32 value, ns_u32 limit) {
    return value > limit ? limit : value;
}

static ns_u32 add_capped(ns_u32 a, ns_u32 b) {
    ns_u32 sum = a + b;

    return sum < a ? 0xFFFFFFFFu : sum;
}

/* A 64-bit byte count, as two halves, in kB. */
static ns_u32 to_kb(const ns_u32 bytes[2]) {
    return bytes[0] >= 0x400u ? 0xFFFFFFFFu : (bytes[0] << 22) | (bytes[1] >> 10);
}

static int less64(const ns_u32 a[2], const ns_u32 b[2]) {
    return a[0] < b[0] || (a[0] == b[0] && a[1] < b[1]);
}

static void minus64(const ns_u32 a[2], const ns_u32 b[2], ns_u32 out[2]) {
    out[1] = a[1] - b[1];
    out[0] = a[0] - b[0] - (a[1] < b[1] ? 1u : 0u);
}

/*
 * Overwrites part of a file only if the file has exactly the size it
 * should, so that a write can never make a file or make one longer.
 */
static int put_in_place(const char *path, ns_u32 file_size, ns_u32 offset, const void *data, ns_u32 length) {
    ns_u32 size = 0;

    if (ns_plat_size(path, &size) != 0 || size != file_size || offset + length > file_size) {
        return 1;
    }
    return ns_plat_write_at(path, offset, data, length);
}

/* ---- sens.txt ------------------------------------------------------------------ */

void ns_sens_format(ns_u8 out[NS_SENS_SIZE], ns_u32 trying, ns_u32 off, ns_u32 ok) {
    ns_out line;

    line.text = out;
    line.at = 0;
    line.capacity = NS_SENS_SIZE - 2u;
    ns_put_text(&line, "NSSENS1 try=");
    ns_put_number(&line, at_most(trying, NS_SENSOR_COUNT), 1);
    ns_put_text(&line, " off=");
    ns_put_hex(&line, off, 1);
    ns_put_text(&line, " ok=");
    ns_put_hex(&line, ok, 1);
    ns_end_line(&line, NS_SENS_SIZE);
}

int ns_sens_parse(const ns_u8 *text, ns_u32 length, ns_u32 *trying, ns_u32 *off, ns_u32 *ok) {
    ns_u8 expected[NS_SENS_SIZE];
    ns_u32 parsed_try;
    ns_u32 parsed_off;
    ns_u32 parsed_ok;
    ns_u32 index;

    if (length != NS_SENS_SIZE) {
        return 1;
    }
    /* "NSSENS1 try=N off=H ok=H": N at 12, H at 18 and 23. */
    if (!is_digit(text[12]) || hex_value(text[18], &parsed_off) != 0 || hex_value(text[23], &parsed_ok) != 0) {
        return 1;
    }
    parsed_try = (ns_u32)(text[12] - (ns_u8)'0');
    if (parsed_try > NS_SENSOR_COUNT) {
        return 1;
    }
    ns_sens_format(expected, parsed_try, parsed_off, parsed_ok);
    for (index = 0; index < NS_SENS_SIZE; index++) {
        if (text[index] != expected[index]) {
            return 1;
        }
    }
    *trying = parsed_try;
    *off = parsed_off;
    *ok = parsed_ok;
    return 0;
}

static void sensor_call(ns_u32 sensor) {
    ns_u8 reply[16];
    ns_u32 a[2];
    ns_u32 b[2];
    ns_u32 c = 0;

    if (sensor == NS_SENSOR_TEMPS) {
        (void)ns_plat_temps(reply);
    } else if (sensor == NS_SENSOR_MEMORY) {
        (void)ns_plat_memory(&a[0], &b[0], &c);
    } else if (sensor == NS_SENSOR_WIRED) {
        (void)ns_plat_net(1, a, b);
    } else {
        (void)ns_plat_net(2, a, b);
    }
}

static int sens_save(int *have_file, ns_u32 trying, ns_u32 off, ns_u32 ok) {
    ns_u8 text[NS_SENS_SIZE];

    ns_sens_format(text, trying, off, ok);
    if (*have_file && put_in_place(NS_PATH_SENS, NS_SENS_SIZE, 0, text, NS_SENS_SIZE) == 0) {
        return 0;
    }
    if (ns_plat_write_all(NS_PATH_SENS, text, NS_SENS_SIZE) != 0) {
        return 1;
    }
    *have_file = 1;
    return 0;
}

/*
 * Calls each sensor for the first time with its number saved in sens.txt
 * beforehand. A call that never comes back (or takes the console down)
 * leaves the number there, and the next start switches that sensor off
 * instead of calling it again. A sensor that has come back once is marked
 * ok and is not tried again, so later starts write nothing here.
 */
static void sensors_prepare(void) {
    ns_u8 text[NS_SENS_SIZE + 1u];
    ns_u32 got = 0;
    ns_u32 trying = 0;
    ns_u32 off = 0;
    ns_u32 ok = 0;
    ns_u32 skipped = 0;
    ns_u32 sensor;
    int have_file = 0;
    int changed = 0;

    if (ns_plat_read(NS_PATH_SENS, text, NS_SENS_SIZE + 1u, &got) == 0 &&
        ns_sens_parse(text, got, &trying, &off, &ok) == 0) {
        have_file = 1;
    } else {
        trying = 0;
        off = 0;
        ok = 0;
        changed = 1;
    }
    if (trying != 0u) {
        off |= 1u << (trying - 1u);
        changed = 1;
    }
    ok &= ~off;
    for (sensor = 1; sensor <= NS_SENSOR_COUNT; sensor++) {
        ns_u32 bit = 1u << (sensor - 1u);

        if ((off & bit) != 0u || (ok & bit) != 0u) {
            continue;
        }
        if (sens_save(&have_file, sensor, off, ok) != 0) {
            /* No way to leave the mark, so do not call it this time. */
            skipped |= bit;
            continue;
        }
        sensor_call(sensor);
        ok |= bit;
        changed = 1;
    }
    if (changed) {
        if (sens_save(&have_file, 0, off, ok) != 0) {
            (void)sens_save(&have_file, 0, off, ok);
        }
    }
    st.sensors_off = (off | skipped) & 15u;
}

static int sensor_on(ns_u32 sensor) {
    return (st.sensors_off & (1u << (sensor - 1u))) == 0u;
}

/* ---- one reading -------------------------------------------------------------- */

static void take_reading(char image[NS_IMAGE_MAX]) {
    ns_reading *r = &st.now;
    ns_u32 high = 0;
    ns_u32 low = 0;
    ns_u32 device;
    ns_u32 index;

    zero(r, (ns_u32)sizeof(*r));
    if (ns_plat_time(&high, &low) == 0 && ns_filetime_to_unix(high, low, &r->unix_time) == 0) {
        r->have_time = 1;
    }
    if (sensor_on(NS_SENSOR_TEMPS) && ns_plat_temps(r->smc) == 0) {
        r->have |= 1u;
        for (index = 0; index < 4u; index++) {
            ns_u32 fraction = r->smc[1u + index * 2u];
            ns_u32 whole = r->smc[2u + index * 2u];

            r->degrees[index] = whole + (fraction >= 128u ? 1u : 0u);
            r->tenths[index] = (fraction * 10u) >> 8;
        }
    }
    if (sensor_on(NS_SENSOR_MEMORY) && ns_plat_memory(&r->pages[0], &r->pages[1], &r->pages[2]) == 0) {
        /*
         * The size of a page is not stated in the headers. A console has
         * 512 MB, so take whichever of 4 KB and 64 KB gives a sane total.
         */
        ns_u32 shift = 0;

        if ((r->pages[0] >> 8) >= 64u && (r->pages[0] >> 8) <= 4096u) {
            shift = 8;
        } else if ((r->pages[0] >> 4) >= 64u && (r->pages[0] >> 4) <= 4096u) {
            shift = 4;
        }
        if (shift != 0u) {
            ns_u32 free_pages = at_most(r->pages[1], r->pages[0]);

            r->have |= 2u;
            r->mem_total_mb = r->pages[0] >> shift;
            r->mem_used_mb = (r->pages[0] - free_pages) >> shift;
        }
    }
    for (device = 0; device < 2u; device++) {
        if (sensor_on(NS_SENSOR_WIRED + device) &&
            ns_plat_net(device + 1u, r->net[device][0], r->net[device][1]) == 0) {
            r->have |= 4u << device;
        }
    }
    if (ns_plat_title(&r->title) != 0) {
        r->title = 0;
    }
    image[0] = 0;
    if (ns_plat_image_name(image, NS_IMAGE_MAX) != 0) {
        image[0] = 0;
    }
    image[NS_IMAGE_MAX - 1u] = 0;
}

/*
 * Network speed: what the byte counters gained since the reading before,
 * per second. Readings are NS_TICK_MS apart, so bytes gained divided by
 * NS_SPEED_DIVISOR is tenths of a kB per second. A device that did not
 * answer both times, or whose counter went backwards, is left out.
 */
#define NS_SPEED_DIVISOR (NS_TICK_MS / 1000u * 1024u / 10u)
#define NS_SPEED_MOST 9999999u

static void work_out_speed(void) {
    const ns_reading *r = &st.now;
    ns_u32 gained[2] = {0u, 0u};
    ns_u32 device;
    ns_u32 way;

    st.have_speed = 0;
    for (device = 0; device < 2u; device++) {
        ns_u32 bit = 4u << device;

        if ((r->have & bit) == 0u || (st.before_have & bit) == 0u ||
            less64(r->net[device][0], st.before_net[device][0]) ||
            less64(r->net[device][1], st.before_net[device][1])) {
            continue;
        }
        for (way = 0; way < 2u; way++) {
            ns_u32 since[2];

            minus64(r->net[device][way], st.before_net[device][way], since);
            gained[way] = add_capped(gained[way], since[0] != 0u ? 0xFFFFFFFFu : since[1]);
        }
        st.have_speed = 1;
    }
    for (way = 0; way < 2u; way++) {
        st.speed_tenths[way] = at_most(gained[way] / NS_SPEED_DIVISOR, NS_SPEED_MOST);
    }
    st.before_have = r->have;
    for (device = 0; device < 2u; device++) {
        for (way = 0; way < 2u; way++) {
            st.before_net[device][way][0] = r->net[device][way][0];
            st.before_net[device][way][1] = r->net[device][way][1];
        }
    }
}

/* ---- which program is running ------------------------------------------------- */

/* Index just past the last backslash, or 0. */
static ns_u32 file_part(const char *image) {
    ns_u32 index = 0;
    ns_u32 start = 0;

    while (image[index] != 0) {
        if (image[index] == '\\') {
            start = index + 1u;
        }
        index++;
    }
    return start;
}

static int name_is_aurora(const char *image) {
    const char *name = image + file_part(image);
    const char *want = "aurora.xex";

    while (*want != 0 && lower(*name) == *want) {
        name++;
        want++;
    }
    return *want == 0 && *name == 0;
}

/* ---- the session and games.txt -------------------------------------------------- */

static void blank_line(ns_u8 *line) {
    ns_out out;

    out.text = line;
    out.at = 0;
    out.capacity = NS_GAME_LINE - 2u;
    ns_end_line(&out, NS_GAME_LINE);
}

/* Seconds since the game was loaded, as of the latest reading. */
static ns_u32 seconds_run(ns_u32 ticks) {
    return NS_START_DELAY_MS / 1000u + ticks * (NS_TICK_MS / 1000u);
}

static void session_line(ns_u8 *line, const ns_session *s) {
    ns_out out;
    ns_time start;
    const char *name = s->image;
    ns_u32 length;
    ns_u32 index;

    out.text = line;
    out.at = 0;
    out.capacity = NS_GAME_LINE - 2u;
    ns_put_text(&out, "G1|");
    ns_put_number(&out, s->number, 6);
    ns_put_char(&out, '|');
    ns_put_hex(&out, s->title, 8);
    ns_put_char(&out, '|');
    if (s->have_start) {
        ns_unix_to_time(s->start, &start);
        ns_put_time(&out, &start);
    } else {
        ns_put_time(&out, 0);
    }
    ns_put_char(&out, '|');
    ns_put_number(&out, at_most(seconds_run(s->ticks), 999999u), 6);
    ns_put_text(&out, "|R|");
    for (index = 0; index < 4u; index++) {
        ns_u32 average = s->temp_count != 0u ? (s->temp_sum[index] + s->temp_count / 2u) / s->temp_count : 0u;

        ns_put_number(&out, at_most(average, 999u), 3);
        ns_put_char(&out, ' ');
        ns_put_number(&out, at_most(s->temp_peak[index], 999u), 3);
        ns_put_char(&out, '|');
    }
    ns_put_number(&out, at_most(s->mem_peak_mb, 9999u), 4);
    ns_put_char(&out, ' ');
    ns_put_number(&out, at_most(s->mem_total_mb, 9999u), 4);
    ns_put_char(&out, '|');
    ns_put_number(&out, at_most(add_capped(s->net_kb[0][0], s->net_kb[1][0]), 999999999u), 9);
    ns_put_char(&out, '|');
    ns_put_number(&out, at_most(add_capped(s->net_kb[0][1], s->net_kb[1][1]), 999999999u), 9);
    ns_put_char(&out, '|');

    /* The name: the path without "\Device\", or its last 48 characters. */
    if (name[0] == '\\' && name[1] == 'D' && name[2] == 'e' && name[3] == 'v' && name[4] == 'i' &&
        name[5] == 'c' && name[6] == 'e' && name[7] == '\\') {
        name += 8;
    }
    length = text_length(name);
    if (length > NS_GAME_NAME) {
        name += length - NS_GAME_NAME;
    }
    while (*name != 0) {
        char c = *name++;

        ns_put_char(&out, (c >= ' ' && c <= '~' && c != '|') ? c : '?');
    }
    ns_end_line(&out, NS_GAME_LINE);
}

/* Adds the latest reading to the session. `image` is the program's name as just read. */
static void session_add(const char *image) {
    ns_session *s = &st.session;
    const ns_reading *r = &st.now;
    ns_u32 device;
    ns_u32 way;
    ns_u32 index;

    s->ticks++;
    /* The program does not change while this thread lives: keep what was last readable. */
    if (r->title != 0u) {
        s->title = r->title;
    }
    if (image[0] != 0) {
        text_copy(s->image, image, NS_IMAGE_MAX);
    }
    st.record = !(name_is_aurora(s->image) || s->title == NS_TITLE_DASHBOARD || (s->image[0] == 0 && s->title == 0u));
    if (!s->have_start && r->have_time && r->unix_time >= seconds_run(s->ticks)) {
        s->start = r->unix_time - seconds_run(s->ticks);
        s->have_start = 1;
    }
    if ((r->have & 1u) != 0u) {
        s->temp_count++;
        for (index = 0; index < 4u; index++) {
            s->temp_sum[index] += r->degrees[index];
            if (r->degrees[index] > s->temp_peak[index]) {
                s->temp_peak[index] = r->degrees[index];
            }
        }
    }
    if ((r->have & 2u) != 0u) {
        s->mem_total_mb = r->mem_total_mb;
        if (r->mem_used_mb > s->mem_peak_mb) {
            s->mem_peak_mb = r->mem_used_mb;
        }
    }
    for (device = 0; device < 2u; device++) {
        if ((r->have & (4u << device)) == 0u) {
            continue;
        }
        /* The first reading, or a counter that went backwards, is the new zero. */
        if (!s->net_based[device] || less64(r->net[device][0], s->net_base[device][0]) ||
            less64(r->net[device][1], s->net_base[device][1])) {
            for (way = 0; way < 2u; way++) {
                s->net_base[device][way][0] = r->net[device][way][0];
                s->net_base[device][way][1] = r->net[device][way][1];
            }
            s->net_based[device] = 1;
        }
        for (way = 0; way < 2u; way++) {
            ns_u32 since[2];

            minus64(r->net[device][way], s->net_base[device][way], since);
            s->net_kb[device][way] = to_kb(since);
        }
    }
}

/* The session's line as it stands now, written over its own place in games.txt. */
static void session_write(void) {
    ns_session *s = &st.session;
    ns_u8 line[NS_GAME_LINE];

    if (!st.games_ok) {
        return;
    }
    if (!s->numbered) {
        s->numbered = 1;
        s->number = st.next_number;
        st.next_number = st.next_number >= 999999u ? 1u : st.next_number + 1u;
    }
    session_line(line, s);
    (void)put_in_place(NS_PATH_GAMES, NS_GAMES_SIZE, (s->number % NS_GAME_LINES) * NS_GAME_LINE, line, NS_GAME_LINE);
}

/*
 * Reads games.txt once at start to find the next session number. A
 * missing file or one of the wrong size is replaced by a blank one; lines
 * that are not session lines are left alone and ignored.
 */
static void games_load(void) {
    ns_u32 got = 0;
    ns_u32 best = 0;
    int found = 0;
    ns_u32 line;

    st.next_number = 1;
    if (ns_plat_read(NS_PATH_GAMES, ns_games_file, NS_GAMES_SIZE + 1u, &got) != 0 || got != NS_GAMES_SIZE) {
        for (line = 0; line < NS_GAME_LINES; line++) {
            blank_line(ns_games_file + line * NS_GAME_LINE);
        }
        st.games_ok = ns_plat_write_all(NS_PATH_GAMES, ns_games_file, NS_GAMES_SIZE) == 0;
        return;
    }
    st.games_ok = 1;
    for (line = 0; line < NS_GAME_LINES; line++) {
        const ns_u8 *text = ns_games_file + line * NS_GAME_LINE;
        ns_u32 number = 0;

        if (text[0] != (ns_u8)'G' || text[1] != (ns_u8)'1' || text[2] != (ns_u8)'|' || text[9] != (ns_u8)'|' ||
            text[NS_GAME_LINE - 2u] != (ns_u8)'\r' || text[NS_GAME_LINE - 1u] != (ns_u8)'\n' ||
            read_number(text + 3, 6, &number) != 0 || number == 0u || number % NS_GAME_LINES != line) {
            continue;
        }
        if (!found || number > best) {
            found = 1;
            best = number;
        }
    }
    if (found) {
        st.next_number = best >= 999999u ? 1u : best + 1u;
    }
}

/* ---- the last ten minutes ---------------------------------------------------------- */

/*
 * Called after every reading. Every second reading becomes a point: the
 * temperatures and memory as just read, and the network speed averaged
 * over the readings since the point before. Nothing is written here.
 */
static void history_add(void) {
    const ns_reading *r = &st.now;
    ns_point *point;
    ns_u32 index;

    if (st.have_speed) {
        st.speed_sum[0] = add_capped(st.speed_sum[0], st.speed_tenths[0]);
        st.speed_sum[1] = add_capped(st.speed_sum[1], st.speed_tenths[1]);
        st.speed_count++;
    }
    if (st.tick % NS_HIST_EVERY != 0u) {
        return;
    }
    point = &st.hist[st.hist_next];
    st.hist_next = (st.hist_next + 1u) % NS_HIST_POINTS;
    if (st.hist_count < NS_HIST_POINTS) {
        st.hist_count++;
    }
    zero(point, (ns_u32)sizeof(*point));
    point->seconds = seconds_run(st.tick);
    if ((r->have & 1u) != 0u) {
        point->have |= 1u;
        for (index = 0; index < 4u; index++) {
            point->temp[index] = (ns_u32)r->smc[2u + index * 2u] * 10u + r->tenths[index];
        }
    }
    if ((r->have & 2u) != 0u) {
        point->have |= 2u;
        point->mem_used_mb = r->mem_used_mb;
    }
    if (st.speed_count != 0u) {
        point->have |= 4u;
        point->speed[0] = st.speed_sum[0] / st.speed_count;
        point->speed[1] = st.speed_sum[1] / st.speed_count;
    }
    st.speed_sum[0] = 0;
    st.speed_sum[1] = 0;
    st.speed_count = 0;
}

/* ---- now.txt ---------------------------------------------------------------------- */

static void now_line(ns_out *out, ns_u32 index) {
    out->text = ns_now_file + index * NS_NOW_LINE;
    out->at = 0;
    out->capacity = NS_NOW_LINE - 2u;
}

static void put_tenths(ns_out *out, const char *label, ns_u32 index) {
    ns_put_text(out, label);
    ns_put_number(out, st.now.smc[2u + index * 2u], 3);
    ns_put_char(out, '.');
    ns_put_number(out, st.now.tenths[index], 1);
}

/* A speed as kB per second with one decimal place. */
static void put_speed(ns_out *out, ns_u32 tenths, ns_u32 digits) {
    ns_put_number(out, tenths / 10u, digits);
    ns_put_char(out, '.');
    ns_put_number(out, tenths % 10u, 1);
}

static void write_now(void) {
    const ns_reading *r = &st.now;
    ns_out out;
    ns_time when;
    const char *image = st.session.image;
    ns_u32 index;

    now_line(&out, 0);
    ns_put_text(&out, "NSNOW1 #");
    ns_put_number(&out, st.boots, 6);
    ns_put_char(&out, ' ');
    if (r->have_time) {
        ns_unix_to_time(r->unix_time, &when);
        ns_put_time(&out, &when);
    } else {
        ns_put_time(&out, 0);
    }
    ns_put_text(&out, "Z run=");
    ns_put_decimal(&out, seconds_run(st.tick));
    ns_put_text(&out, " s");
    ns_end_line(&out, NS_NOW_LINE);

    now_line(&out, 1);
    ns_put_text(&out, "title=");
    ns_put_hex(&out, st.session.title, 8);
    ns_put_text(&out, " record=");
    ns_put_number(&out, st.record ? 1u : 0u, 1);
    ns_put_text(&out, " session=");
    ns_put_number(&out, st.session.numbered ? st.session.number : 0u, 6);
    ns_end_line(&out, NS_NOW_LINE);

    now_line(&out, 2);
    ns_put_text(&out, "img=");
    while (*image != 0) {
        char c = *image++;

        ns_put_char(&out, (c >= ' ' && c <= '~') ? c : '?');
    }
    ns_end_line(&out, NS_NOW_LINE);

    now_line(&out, 3);
    if ((r->have & 1u) != 0u) {
        put_tenths(&out, "temp cpu=", 0);
        put_tenths(&out, " gpu=", 1);
        put_tenths(&out, " ram=", 2);
        put_tenths(&out, " case=", 3);
        ns_put_text(&out, " fan=");
        ns_put_number(&out, r->smc[9], 3);
    } else {
        ns_put_text(&out, "temp none");
    }
    ns_end_line(&out, NS_NOW_LINE);

    now_line(&out, 4);
    ns_put_text(&out, "smc=");
    if ((r->have & 1u) != 0u) {
        for (index = 0; index < 16u; index++) {
            if (index != 0u) {
                ns_put_char(&out, ' ');
            }
            ns_put_hex(&out, r->smc[index], 2);
        }
    } else {
        ns_put_text(&out, "none");
    }
    ns_end_line(&out, NS_NOW_LINE);

    now_line(&out, 5);
    if ((r->have & 2u) != 0u) {
        ns_put_text(&out, "mem used=");
        ns_put_number(&out, at_most(r->mem_used_mb, 9999u), 4);
        ns_put_text(&out, " total=");
        ns_put_number(&out, at_most(r->mem_total_mb, 9999u), 4);
        ns_put_text(&out, " MB pages=");
        ns_put_hex(&out, r->pages[0], 8);
        ns_put_char(&out, ',');
        ns_put_hex(&out, r->pages[1], 8);
        ns_put_char(&out, ',');
        ns_put_hex(&out, r->pages[2], 8);
    } else {
        ns_put_text(&out, "mem none");
    }
    ns_end_line(&out, NS_NOW_LINE);

    now_line(&out, 6);
    ns_put_text(&out, "net");
    for (index = 0; index < 2u; index++) {
        ns_put_text(&out, index == 0u ? " wired" : " wifi");
        if ((r->have & (4u << index)) != 0u) {
            ns_put_text(&out, " rx=");
            ns_put_number(&out, at_most(to_kb(r->net[index][0]), 999999999u), 9);
            ns_put_text(&out, " tx=");
            ns_put_number(&out, at_most(to_kb(r->net[index][1]), 999999999u), 9);
            ns_put_text(&out, " kB");
        } else {
            ns_put_text(&out, " none");
        }
    }
    ns_end_line(&out, NS_NOW_LINE);

    now_line(&out, 7);
    ns_put_text(&out, "sensors off=");
    ns_put_hex(&out, st.sensors_off, 1);
    ns_put_text(&out, " games=");
    ns_put_number(&out, st.games_ok ? 1u : 0u, 1);
    ns_put_text(&out, " next=");
    ns_put_number(&out, st.next_number, 6);
    ns_end_line(&out, NS_NOW_LINE);

    now_line(&out, 8);
    if (st.have_speed) {
        ns_put_text(&out, "speed down=");
        put_speed(&out, st.speed_tenths[0], 6);
        ns_put_text(&out, " up=");
        put_speed(&out, st.speed_tenths[1], 6);
        ns_put_text(&out, " kB/s");
    } else {
        ns_put_text(&out, "speed none");
    }
    ns_end_line(&out, NS_NOW_LINE);

    now_line(&out, NS_NOW_HEAD);
    ns_put_text(&out, "hist points=");
    ns_put_number(&out, st.hist_count, 2);
    ns_put_text(&out, " step=");
    ns_put_decimal(&out, NS_HIST_EVERY * (NS_TICK_MS / 1000u));
    ns_put_text(&out, " s oldest first");
    ns_end_line(&out, NS_NOW_LINE);

    for (index = 0; index < NS_HIST_POINTS; index++) {
        now_line(&out, NS_NOW_HEAD + 1u + index);
        if (index < st.hist_count) {
            const ns_point *point =
                &st.hist[(st.hist_next + NS_HIST_POINTS - st.hist_count + index) % NS_HIST_POINTS];
            ns_u32 part;

            ns_put_text(&out, "h|");
            ns_put_number(&out, at_most(point->seconds, 999999u), 6);
            for (part = 0; part < 4u; part++) {
                ns_put_char(&out, '|');
                if ((point->have & 1u) != 0u) {
                    ns_put_number(&out, point->temp[part] / 10u, 3);
                    ns_put_char(&out, '.');
                    ns_put_number(&out, point->temp[part] % 10u, 1);
                } else {
                    ns_put_text(&out, "---.-");
                }
            }
            ns_put_char(&out, '|');
            if ((point->have & 2u) != 0u) {
                ns_put_number(&out, at_most(point->mem_used_mb, 9999u), 4);
            } else {
                ns_put_text(&out, "----");
            }
            for (part = 0; part < 2u; part++) {
                ns_put_char(&out, '|');
                if ((point->have & 4u) != 0u) {
                    put_speed(&out, point->speed[part], 6);
                } else {
                    ns_put_text(&out, "------.-");
                }
            }
        }
        ns_end_line(&out, NS_NOW_LINE);
    }

    if (put_in_place(NS_PATH_NOW, NS_NOW_SIZE, 0, ns_now_file, NS_NOW_SIZE) != 0) {
        (void)ns_plat_write_all(NS_PATH_NOW, ns_now_file, NS_NOW_SIZE);
    }
}

/* ---- the loop ------------------------------------------------------------------------ */

static void tick(void) {
    char image[NS_IMAGE_MAX];
    ns_u32 slot;

    take_reading(image);
    work_out_speed();
    session_add(image);
    history_add();

    /* Writing: only at two minutes after loading and each whole minute after. */
    if (st.tick < NS_SLOT_FIRST || (st.tick - NS_SLOT_FIRST) % NS_GAME_EVERY != 0u) {
        return;
    }
    slot = (st.tick - NS_SLOT_FIRST) / NS_GAME_EVERY;
    if (slot == 0u) {
        ns_mark_good(st.boots);
    } else if (slot % 2u == 0u) {
        write_now();
    } else if (st.record) {
        session_write();
    }
}

int ns_run_stage2(void) {
    int result;

    zero(&st, (ns_u32)sizeof(st));
    result = ns_start(&st.boots);
    if (result != NS_RUN_OK) {
        return result;
    }
    sensors_prepare();
    ns_write_log_line(st.boots, 2, st.sensors_off);
    games_load();

    for (;;) {
        if (ns_plat_sleep_ms(NS_TICK_MS) != 0) {
            return NS_RUN_INTERRUPTED;
        }
        st.tick++;
        tick();
    }
}
