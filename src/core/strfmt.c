/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file strfmt.c
 * \brief printf-subset formatter, sized for the 16K program bank.
 *
 * The conversions are the ones retro games actually need: decimal,
 * unsigned, hex, strings, chars, zero-padded widths. Everything else
 * printf does (floats, precision, longs, justification) is deliberately
 * absent: each costs library code the .nex cannot afford and none
 * appears in score/lives/time/coords rendering.
 *
 * Values are read as 16-bit on purpose (see atma_vstrfmt), so host and
 * zxn produce byte-identical output for the same bit pattern.
 */

#include <stdarg.h>
#include "atma/engine.h"

/** Write cursor: end bounds the data region, len counts untruncated. */
typedef struct {
    char *dst;  /**< Next write position (within the caller's buffer). */
    char *end;  /**< Last slot usable for data; the NUL goes at end+1. */
    u16 len;    /**< Total length the format WOULD produce. */
} sink;

/**
 * \brief Emit one character through the bounded cursor.
 *
 * Always counts toward len; writes only while the data region has room,
 * so truncation leaves the final slot for the NUL.
 */
static void sink_put(sink *s, char c)
{
    if (s->dst < s->end) *s->dst++ = c;
    ++s->len;
}

static const char hex_digits[] = "0123456789abcdef";

/**
 * \brief Emit v in the given base (10 or 16), zero-padded to width.
 *
 * Decimal is repeated /10 (the one libcally-expensive thing here; sdcc
 * links its small __divuint for it). Hex is shifts, free. Digits come
 * out right-to-left into a 5-byte scratch (u16 max is 5 decimal digits),
 * then padding, then the digits forward.
 */
static void emit_unsigned(sink *s, u16 v, u8 base, u8 width)
{
    char digits[5];
    u8 n = 0;

    do {
        if (base == 16) {
            digits[n++] = hex_digits[v & 15];
            v >>= 4;
        } else {
            digits[n++] = (char)('0' + v % 10);
            v /= 10;
        }
    } while (v);

    while (width > n) {          /* zero-fill is the only fill */
        sink_put(s, '0');
        --width;
    }
    while (n) sink_put(s, digits[--n]);
}

/**
 * \brief Emit a signed value, sign first, width counting the sign.
 *
 * The magnitude is computed in u16 space, which is the whole -32768
 * trick: negating in i16 overflows (32768 has no positive i16), but
 * (u16)0 - (u16)v is well-defined two's complement and gives 32768.
 */
static void emit_signed(sink *s, i16 raw, u8 width)
{
    u16 mag = (u16)raw;

    if (raw < 0) {
        sink_put(s, '-');
        mag = (u16)0 - mag;
        if (width) --width;      /* "%05d" of -42 is "-0042", like printf */
    }
    emit_unsigned(s, mag, 10, width);
}

u16 atma_vstrfmt(char *dst, u16 size, const char *fmt, va_list ap)
{
    sink s;

    s.dst = dst;
    /* Data may fill slots 0..size-2; slot size-1 is reserved for the
     * NUL. With size 0 there is no data region (and possibly no buffer:
     * dst may be NULL), so end = dst stops every write. */
    s.end = (size > 0) ? dst + (size - 1) : dst;
    s.len = 0;

    while (*fmt) {
        if (*fmt != '%') {
            sink_put(&s, *fmt++);
            continue;
        }
        ++fmt;                       /* past '%' */

        if (*fmt == '%') {           /* "%%": one literal percent */
            sink_put(&s, '%');
            ++fmt;
            continue;
        }

        /* Zero-fill flag: accepted because zero-fill is the only fill
         * we do; "%5u" and "%05u" are the same conversion here. */
        if (*fmt == '0') ++fmt;

        {
            u8 width = 0;
            u8 ndigits = 0;

            while (*fmt >= '0' && *fmt <= '9' && ndigits < 2) {
                width = (u8)(width * 10 + (*fmt - '0'));
                ++fmt;
                ++ndigits;
            }

            switch (*fmt) {
            case 'd':
                emit_signed(&s, (i16)(u16)va_arg(ap, int), width);
                break;
            case 'u':
                emit_unsigned(&s, (u16)va_arg(ap, int), 10, width);
                break;
            case 'x':
                emit_unsigned(&s, (u16)va_arg(ap, int), 16, width);
                break;
            case 'c':
                sink_put(&s, (char)va_arg(ap, int));
                break;
            case 's': {
                const char *p = va_arg(ap, const char *);
                if (!p) p = "(null)";
                while (*p) sink_put(&s, *p++);
                break;
            }
            case '\0':               /* lone trailing '%': literal */
                sink_put(&s, '%');
                break;
            default:
                /* Unknown conversion: emit it literally and consume
                 * nothing. Later args misalign; that is the visible
                 * failure, and the test suite pins the known set. */
                sink_put(&s, '%');
                sink_put(&s, *fmt);
                break;
            }
            if (*fmt) ++fmt;         /* past the conversion character */
        }
    }

    if (size > 0) *s.dst = '\0';
    return s.len;
}

u16 atma_strfmt(char *dst, u16 size, const char *fmt, ...)
{
    u16 len;
    va_list ap;

    va_start(ap, fmt);
    len = atma_vstrfmt(dst, size, fmt, ap);
    va_end(ap);
    return len;
}

void atma_logf(const char *fmt, ...)
{
    static char line[96];            /* one shared line; see header note */
    va_list ap;

    va_start(ap, fmt);
    atma_vstrfmt(line, sizeof line, fmt, ap);
    va_end(ap);
    atma_log(line);
}
