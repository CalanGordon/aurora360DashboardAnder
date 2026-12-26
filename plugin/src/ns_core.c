/*
 * Nightsilk Stats - portable logic. See ns_core.h.
 *
 * Rules kept here: 32-bit integer maths only (no floating point, no
 * 64-bit division), no library calls, no memory outside the buffers the
 * caller passes in and the one static buffer below.
 */
#include "ns_core.h"
#include "ns_platform.h"
#include "ns_text.h"

/* ---- writing text into a fixed buffer (ns_text.h) ---------------------------- */

void ns_put_char(ns_out *out, char c) {
    if (out->at < out->capacity) {
        out->text[out->at++] = (ns_u8)c;
    }
}

void ns_put_text(ns_out *out, const char *text) {
    while (*text != 0) {
        ns_put_char(out, *text++);
    }
}

void ns_put_number(ns_out *out, ns_u32 value, ns_u32 digits) {
    char reversed[10];
    ns_u32 count = 0;

    if (digits > 10u) {
        digits = 10u;
    }
    while (count < digits) {
        reversed[count++] = (char)('0' + (char)(value % 10u));
        value /= 10u;
    }
    while (count > 0u) {
        ns_put_char(out, reversed[--count]);
    }
}

void ns_put_decimal(ns_out *out, ns_u32 value) {
    ns_u32 digits = 1;
    ns_u32 rest = value;

    while (rest >= 10u) {
        rest /= 10u;
        digits++;
    }
    ns_put_number(out, value, digits);
}

void ns_put_hex(ns_out *out, ns_u32 value, ns_u32 digits) {
    if (digits > 8u) {
        digits = 8u;
    }
    while (digits > 0u) {
        ns_u32 nibble = (value >> ((digits - 1u) * 4u)) & 15u;

        ns_put_char(out, (char)(nibble < 10u ? '0' + (char)nibble : 'A' + (char)(nibble - 10u)));
        digits--;
    }
}

void ns_put_time(ns_out *out, const ns_time *when) {
    ns_time zero;

    if (when == 0) {
        zero.year = zero.month = zero.day = 0;
        zero.hour = zero.minute = zero.second = 0;
        when = &zero;
    }
    ns_put_number(out, when->year, 4);
    ns_put_char(out, '-');
    ns_put_number(out, when->month, 2);
    ns_put_char(out, '-');
    ns_put_number(out, when->day, 2);
    ns_put_char(out, ' ');
    ns_put_number(out, when->hour, 2);
    ns_put_char(out, ':');
    ns_put_number(out, when->minute, 2);
    ns_put_char(out, ':');
    ns_put_number(out, when->second, 2);
}

void ns_end_line(ns_out *out, ns_u32 size) {
    while (out->at < size - 2u) {
        out->text[out->at++] = (ns_u8)' ';
    }
    out->at = size;
    out->text[size - 2u] = (ns_u8)'\r';
    out->text[size - 1u] = (ns_u8)'\n';
}

/* ---- time ---------------------------------------------------------------- */

/* 1970-01-01 as a FILETIME: 116444736000000000. */
#define NS_EPOCH_HIGH 0x019DB1DEu
#define NS_EPOCH_LOW  0xD53E8000u
#define NS_TICKS_PER_SECOND 10000000u

int ns_filetime_to_unix(ns_u32 high, ns_u32 low, ns_u32 *seconds) {
    ns_u32 borrow = low < NS_EPOCH_LOW ? 1u : 0u;
    ns_u32 remainder = 0;
    ns_u32 quotient_high = 0;
    ns_u32 quotient_low = 0;
    int index;

    if (high < NS_EPOCH_HIGH || (high == NS_EPOCH_HIGH && borrow != 0u)) {
        return 1;
    }
    low -= NS_EPOCH_LOW;
    high -= NS_EPOCH_HIGH + borrow;

    /*
     * Long division of the 64-bit value by ten million, one byte at a
     * time. The remainder stays below 2^24, so remainder * 256 + byte
     * fits in 32 bits and each step yields one byte of the quotient.
     */
    for (index = 7; index >= 0; index--) {
        ns_u32 byte = index >= 4 ? (high >> ((ns_u32)(index - 4) * 8u)) & 0xFFu
                                 : (low >> ((ns_u32)index * 8u)) & 0xFFu;
        ns_u32 current = (remainder << 8) | byte;
        ns_u32 digit = current / NS_TICKS_PER_SECOND;

        remainder = current - digit * NS_TICKS_PER_SECOND;
        quotient_high = (quotient_high << 8) | (quotient_low >> 24);
        quotient_low = (quotient_low << 8) | digit;
    }
    if (quotient_high != 0u) {
        return 1;
    }
    *seconds = quotient_low;
    return 0;
}

void ns_unix_to_time(ns_u32 seconds, ns_time *out) {
    ns_u32 days = seconds / 86400u;
    ns_u32 rest = seconds - days * 86400u;
    /* Days to a date in the Gregorian calendar (H. Hinnant's method). */
    ns_u32 z = days + 719468u;
    ns_u32 era = z / 146097u;
    ns_u32 day_of_era = z - era * 146097u;
    ns_u32 year_of_era =
        (day_of_era - day_of_era / 1460u + day_of_era / 36524u - day_of_era / 146096u) / 365u;
    ns_u32 day_of_year = day_of_era - (365u * year_of_era + year_of_era / 4u - year_of_era / 100u);
    ns_u32 month_index = (5u * day_of_year + 2u) / 153u;

    out->day = day_of_year - (153u * month_index + 2u) / 5u + 1u;
    out->month = month_index < 10u ? month_index + 3u : month_index - 9u;
    out->year = year_of_era + era * 400u + (out->month <= 2u ? 1u : 0u);
    out->hour = rest / 3600u;
    rest -= out->hour * 3600u;
    out->minute = rest / 60u;
    out->second = rest - out->minute * 60u;
}

/* ---- boot.txt -------------------------------------------------------------- */

void ns_boot_format(ns_u8 out[NS_BOOT_SIZE], ns_u32 fails, ns_u32 boots) {
    ns_out line;

    line.text = out;
    line.at = 0;
    line.capacity = NS_BOOT_SIZE - 2u;
    ns_put_text(&line, "NSBOOT1 fails=");
    ns_put_number(&line, fails > 9u ? 9u : fails, 1);
    ns_put_text(&line, " boots=");
    ns_put_number(&line, boots % 1000000u, 6);
    ns_end_line(&line, NS_BOOT_SIZE);
}

static int is_digit(ns_u8 c) {
    return c >= (ns_u8)'0' && c <= (ns_u8)'9';
}

int ns_boot_parse(const ns_u8 *text, ns_u32 length, ns_u32 *fails, ns_u32 *boots) {
    ns_u8 expected[NS_BOOT_SIZE];
    ns_u32 parsed_fails;
    ns_u32 parsed_boots = 0;
    ns_u32 index;

    if (length != NS_BOOT_SIZE) {
        return 1;
    }
    /* "NSBOOT1 fails=N boots=NNNNNN": N at 14, NNNNNN at 22 to 27. */
    if (!is_digit(text[14])) {
        return 1;
    }
    parsed_fails = (ns_u32)(text[14] - (ns_u8)'0');
    for (index = 22; index < 28u; index++) {
        if (!is_digit(text[index])) {
            return 1;
        }
        parsed_boots = parsed_boots * 10u + (ns_u32)(text[index] - (ns_u8)'0');
    }
    /* Every other byte must be exactly what ns_boot_format writes. */
    ns_boot_format(expected, parsed_fails, parsed_boots);
    for (index = 0; index < NS_BOOT_SIZE; index++) {
        if (text[index] != expected[index]) {
            return 1;
        }
    }
    *fails = parsed_fails;
    *boots = parsed_boots;
    return 0;
}

/* ---- log.txt ---------------------------------------------------------------- */

static void log_format(ns_u8 *out, ns_u32 boots, const ns_time *when, const char *what, const char *image) {
    ns_out line;

    line.text = out;
    line.at = 0;
    line.capacity = NS_LOG_LINE - 2u;
    ns_put_char(&line, '#');
    ns_put_number(&line, boots % 1000000u, 6);
    ns_put_char(&line, ' ');
    ns_put_time(&line, when);
    ns_put_text(&line, what);
    while (image != 0 && *image != 0) {
        char c = *image++;
        ns_put_char(&line, (c >= ' ' && c <= '~') ? c : '?');
    }
    ns_end_line(&line, NS_LOG_LINE);
}

void ns_log_format(ns_u8 out[NS_LOG_LINE], ns_u32 boots, const ns_time *when, const char *image) {
    log_format(out, boots, when, "Z NS stage1 ok img=", image);
}

void ns_log_format2(ns_u8 out[NS_LOG_LINE], ns_u32 boots, const ns_time *when, ns_u32 off, const char *image) {
    char what[] = "Z NS stage2 ok off=0 img=";

    what[19] = (char)((off & 15u) < 10u ? '0' + (char)(off & 15u) : 'A' + (char)((off & 15u) - 10u));
    log_format(out, boots, when, what, image);
}

/* ---- the thread ---------------------------------------------------------------- */

/* A whole fresh log.txt is built here before it is written in one go. */
static ns_u8 ns_log_file[NS_LOG_SIZE];

void ns_write_log_line(ns_u32 boots, int stage, ns_u32 off) {
    ns_u8 line[NS_LOG_LINE];
    char image[100];
    ns_time now;
    const ns_time *when = 0;
    ns_u32 high = 0;
    ns_u32 low = 0;
    ns_u32 seconds = 0;
    ns_u32 size = 0;
    ns_u32 slot = boots % NS_LOG_LINES;
    ns_u32 index;

    image[0] = 0;
    if (ns_plat_image_name(image, (ns_u32)sizeof(image)) != 0) {
        image[0] = 0;
    }
    image[sizeof(image) - 1u] = 0;
    if (ns_plat_time(&high, &low) == 0 && ns_filetime_to_unix(high, low, &seconds) == 0) {
        ns_unix_to_time(seconds, &now);
        when = &now;
    }
    if (stage == 1) {
        ns_log_format(line, boots, when, image);
    } else {
        ns_log_format2(line, boots, when, off, image);
    }

    /* The usual case: the file is the right size, so change one line in place. */
    if (ns_plat_size(NS_PATH_LOG, &size) == 0 && size == NS_LOG_SIZE) {
        if (ns_plat_write_at(NS_PATH_LOG, slot * NS_LOG_LINE, line, NS_LOG_LINE) == 0) {
            return;
        }
    }
    /* Missing or the wrong size: write a fresh file of blank lines. */
    for (index = 0; index < NS_LOG_SIZE; index++) {
        ns_u32 column = index % NS_LOG_LINE;
        ns_log_file[index] = column == NS_LOG_LINE - 2u   ? (ns_u8)'\r'
                             : column == NS_LOG_LINE - 1u ? (ns_u8)'\n'
                                                          : (ns_u8)' ';
    }
    for (index = 0; index < NS_LOG_LINE; index++) {
        ns_log_file[slot * NS_LOG_LINE + index] = line[index];
    }
    (void)ns_plat_write_all(NS_PATH_LOG, ns_log_file, NS_LOG_SIZE);
}

int ns_start(ns_u32 *boots_out) {
    ns_u8 boot[NS_BOOT_SIZE + 1u];
    ns_u32 got = 0;
    ns_u32 size = 0;
    ns_u32 fails = 0;
    ns_u32 boots = 0;

    /* Touch nothing until the console has been up for a while. */
    if (ns_plat_sleep_ms(NS_START_DELAY_MS) != 0) {
        return NS_RUN_INTERRUPTED;
    }
    /* No hard drive (or no folder and no way to make one): do nothing. */
    if (ns_plat_dir_ensure(NS_DIR) != 0) {
        return NS_RUN_NO_DRIVE;
    }
    /* The switch: a file called off.txt. */
    if (ns_plat_size(NS_PATH_OFF, &size) == 0) {
        return NS_RUN_OFF;
    }

    /*
     * Boot guard. boot.txt counts starts that never reached "good". A
     * missing or damaged file counts as none. One byte too many is read
     * so that a file that is too long is seen as damaged.
     */
    if (ns_plat_read(NS_PATH_BOOT, boot, NS_BOOT_SIZE + 1u, &got) != 0 ||
        ns_boot_parse(boot, got, &fails, &boots) != 0) {
        fails = 0;
        boots = 0;
    }
    if (fails >= NS_MAX_FAILS) {
        return NS_RUN_GUARD;
    }
    boots = (boots + 1u) % 1000000u;
    ns_boot_format(boot, fails + 1u, boots);
    if (ns_plat_write_all(NS_PATH_BOOT, boot, NS_BOOT_SIZE) != 0) {
        /* Without a saved count there is no guard, so stop here. */
        return NS_RUN_GUARD_WRITE;
    }
    *boots_out = boots;
    return NS_RUN_OK;
}

void ns_mark_good(ns_u32 boots) {
    ns_u8 boot[NS_BOOT_SIZE];

    ns_boot_format(boot, 0, boots);
    if (ns_plat_write_at(NS_PATH_BOOT, 0, boot, NS_BOOT_SIZE) != 0) {
        (void)ns_plat_write_all(NS_PATH_BOOT, boot, NS_BOOT_SIZE);
    }
}

int ns_run_stage1(void) {
    ns_u32 boots = 0;
    int result = ns_start(&boots);

    if (result != NS_RUN_OK) {
        return result;
    }
    /* The one job of stage 1. Any failure inside is skipped. */
    ns_write_log_line(boots, 1, 0);

    /* Still running two minutes after loading: this start was good. */
    if (ns_plat_sleep_ms(NS_GOOD_AFTER_MS - NS_START_DELAY_MS) != 0) {
        return NS_RUN_INTERRUPTED;
    }
    ns_mark_good(boots);
    return NS_RUN_OK;
}
