/*
 * Nightsilk Stats - writing text into fixed buffers. Used by the portable
 * logic only. Nothing here can write past the buffer it is given.
 */
#ifndef NS_TEXT_H
#define NS_TEXT_H

#include "ns_core.h"

typedef struct ns_out {
    ns_u8 *text;
    ns_u32 at;
    ns_u32 capacity;
} ns_out;

void ns_put_char(ns_out *out, char c);
void ns_put_text(ns_out *out, const char *text);
/* The lowest `digits` decimal digits of `value`, zero padded. */
void ns_put_number(ns_out *out, ns_u32 value, ns_u32 digits);
/* `value` in decimal with no padding. */
void ns_put_decimal(ns_out *out, ns_u32 value);
/* The lowest `digits` hexadecimal digits of `value`, upper case. */
void ns_put_hex(ns_out *out, ns_u32 value, ns_u32 digits);
/* "YYYY-MM-DD HH:MM:SS"; all zeros when `when` is NULL. */
void ns_put_time(ns_out *out, const ns_time *when);
/* Fills the rest of a `size`-byte line with spaces and ends it with CR LF. */
void ns_end_line(ns_out *out, ns_u32 size);

#endif
