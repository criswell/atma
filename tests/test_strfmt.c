/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file test_strfmt.c
 * \brief Unit tests for the atma_strfmt printf subset.
 *
 * Runs on host only (plain gcc, no SDL, no zxn): the formatter is pure
 * C with no platform dependencies, so this is the engine's first module
 * under the "test gate" (host-compiled assertions in CI), while
 * rendering stays under the demo gate (a human looking at pixels).
 *
 * Three layers of testing live here:
 *
 * 1. Pinned vectors: every documented conversion and the documented
 *    traps (-32768, truncation, NUL-termination) asserted literally.
 *    These fail loudly if behavior drifts, and double as an executable
 *    version of the header contract.
 * 2. Promotion discipline: u8/i16 arguments through varargs, which is
 *    the classic C trap (u8 promotes to int; va_arg must read int).
 * 3. Differential testing against the host's real snprintf: a few
 *    hundred randomized cases across the whole supported subset. Any
 *    disagreement is a bug in atma_strfmt or an undocumented divergence,
 *    which the contract in engine.h must then be corrected to describe.
 *
 * The header self-containment check is folded in for free: this file's
 * first atma include is engine.h, standalone, so a missing include in
 * that header fails this build, not some unrelated .c later.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <limits.h>

#include "test_harness.h"
#include "atma/engine.h"

/* ------------------------------------------------------------------ */
/* Layer 1: pinned vectors (the documented contract, asserted)         */
/* ------------------------------------------------------------------ */

static void test_plain_text_passes_through(void)
{
    char buf[32];

    CHECK(atma_strfmt(buf, sizeof buf, "no conversions here") == 19);
    CHECK_STR(buf, "no conversions here");
}

static void test_decimal_signed(void)
{
    char buf[32];

    atma_strfmt(buf, sizeof buf, "%d", 0);
    CHECK_STR(buf, "0");
    atma_strfmt(buf, sizeof buf, "%d", 42);
    CHECK_STR(buf, "42");
    atma_strfmt(buf, sizeof buf, "%d", -7);
    CHECK_STR(buf, "-7");
    atma_strfmt(buf, sizeof buf, "%d", 32767);
    CHECK_STR(buf, "32767");
    atma_strfmt(buf, sizeof buf, "%d", (i16)-1);
    CHECK_STR(buf, "-1");
}

/* The named trap: -32768 cannot be negated in i16 (32768 does not fit);
 * the magnitude must be computed in u16 space. Regression guard for
 * emit_signed. */
static void test_min_int_is_the_special_value(void)
{
    char buf[32];

    atma_strfmt(buf, sizeof buf, "%d", (i16)-32768);
    CHECK_STR(buf, "-32768");
}

static void test_unsigned_and_hex(void)
{
    char buf[32];

    atma_strfmt(buf, sizeof buf, "%u", 65535u);
    CHECK_STR(buf, "65535");
    atma_strfmt(buf, sizeof buf, "%u", 0u);
    CHECK_STR(buf, "0");
    atma_strfmt(buf, sizeof buf, "%x", 0x1234u);
    CHECK_STR(buf, "1234");
    atma_strfmt(buf, sizeof buf, "%x", 0u);
    CHECK_STR(buf, "0");
    /* Hex of a value with the top bit set: the 16-bit view of -1. */
    atma_strfmt(buf, sizeof buf, "%x", 0xFFFFu);
    CHECK_STR(buf, "ffff");
}

static void test_zero_fill_width(void)
{
    char buf[32];

    /* The score case that names the feature. */
    atma_strfmt(buf, sizeof buf, "%05u", 133u);
    CHECK_STR(buf, "00133");
    /* Width exactly met: no padding, no truncation. */
    atma_strfmt(buf, sizeof buf, "%05u", 12345u);
    CHECK_STR(buf, "12345");
    /* Width larger than 5 digits: extra digits are emitted, never
     * truncated to fit the width (printf agrees). */
    atma_strfmt(buf, sizeof buf, "%03u", 30009u);
    CHECK_STR(buf, "30009");
    /* %5u and %05u are the same conversion here (zero-fill only). */
    atma_strfmt(buf, sizeof buf, "%5u", 42u);
    CHECK_STR(buf, "00042");
    /* Width counts the sign. */
    atma_strfmt(buf, sizeof buf, "%05d", -42);
    CHECK_STR(buf, "-0042");
    /* Zero width edge: "%00u" must not loop forever. */
    atma_strfmt(buf, sizeof buf, "%00u", 7u);
    CHECK_STR(buf, "7");
}

static void test_strings_chars_percent(void)
{
    char buf[32];

    atma_strfmt(buf, sizeof buf, "%s", "world");
    CHECK_STR(buf, "world");
    atma_strfmt(buf, sizeof buf, "%s", "");
    CHECK_STR(buf, "");
    atma_strfmt(buf, sizeof buf, "%c%c", 'a', 'b');
    CHECK_STR(buf, "ab");
    atma_strfmt(buf, sizeof buf, "100%%");
    CHECK_STR(buf, "100%");
    /* Documented: a NULL %s prints (null), not a crash. */
    atma_strfmt(buf, sizeof buf, "%s", (const char *)NULL);
    CHECK_STR(buf, "(null)");
}

/* Empty format: the loop runs zero times, the NUL still lands. */
static void test_empty_format(void)
{
    char buf[8];

    CHECK(atma_strfmt(buf, sizeof buf, "") == 0);
    CHECK_STR(buf, "");
}

/* Unknown conversion: emitted literally, no crash, arg walk not advanced
 * (documented misalignment is the visible failure mode). */
static void test_unknown_conversion_is_literal(void)
{
    char buf[32];

    atma_strfmt(buf, sizeof buf, "%y");
    CHECK_STR(buf, "%y");
}

/* Trailing lone '%': literal, no overrun past the NUL. */
static void test_trailing_percent_is_literal(void)
{
    char buf[32];

    atma_strfmt(buf, sizeof buf, "50%");
    CHECK_STR(buf, "50%");
}

/* ------------------------------------------------------------------ */
/* Layer 2: truncation contract (both halves)                          */
/* ------------------------------------------------------------------ */

static void test_truncation_terminates_and_counts(void)
{
    char buf[5];                     /* room for 4 data chars + NUL */
    u16 len;

    /* Data is clipped at size-1 and the NUL lands. */
    len = atma_strfmt(buf, sizeof buf, "%05u", 12345u);
    CHECK(len == 5);                 /* untruncated length reported */
    CHECK_STR(buf, "1234");
    CHECK(buf[4] == '\0');

    /* Exactly one slot: room for nothing but the NUL. */
    memset(buf, 'X', sizeof buf);
    len = atma_strfmt(buf, 1, "%d", 999);
    CHECK(len == 3);
    CHECK(buf[0] == '\0');

    /* size 0: nothing written, dst may even be NULL, length still
     * measured. */
    len = atma_strfmt(NULL, 0, "%d", 999);
    CHECK(len == 3);

    /* Truncation mid-conversion: a %05u clipped after two digits. */
    memset(buf, 'X', sizeof buf);
    len = atma_strfmt(buf, 3, "%05u", 12345u);
    CHECK(len == 5);
    CHECK_STR(buf, "12");
    CHECK(buf[2] == '\0');
}

/* ------------------------------------------------------------------ */
/* Layer 3: varargs promotion discipline                               */
/* ------------------------------------------------------------------ */

/* u8 and i16 arguments promote to int inside a variadic call; the
 * formatter must read va_arg(ap, int) and narrow itself. A va_arg(ap,
 * u8) implementation reads the wrong slot: this test is its regression
 * guard. The u8 values are chosen with the top bit set to make any
 * sign-extension mistake visible. */
static void test_promotion_of_small_types(void)
{
    char buf[32];
    u8 small_u8 = 200;
    u16 small_u16 = 40000;
    i16 small_i16 = -300;
    const char *tail = "end";

    atma_strfmt(buf, sizeof buf, "%u", small_u8);
    CHECK_STR(buf, "200");
    atma_strfmt(buf, sizeof buf, "%u", small_u16);
    CHECK_STR(buf, "40000");
    atma_strfmt(buf, sizeof buf, "%d", small_i16);
    CHECK_STR(buf, "-300");
    /* Mixed types in one call: each slot consumed at its own width. */
    atma_strfmt(buf, sizeof buf, "%u:%s", small_u8, tail);
    CHECK_STR(buf, "200:end");
    atma_strfmt(buf, sizeof buf, "%d:%u:%s", small_i16, small_u16, tail);
    CHECK_STR(buf, "-300:40000:end");
}

/* ------------------------------------------------------------------ */
/* Layer 4: differential testing against host snprintf                 */
/* ------------------------------------------------------------------ */

/* xorshift16: tiny, deterministic, portable PRNG so every CI run tests
 * the same case set. */
static u16 xorshift16(u16 *state)
{
    u16 x = *state;
    x ^= (u16)(x << 7);
    x &= 0xFFFF;
    x ^= (u16)(x >> 9);
    x ^= (u16)(x << 8);
    x &= 0xFFFF;
    *state = x;
    return x;
}

/* One differential case: format the same values through atma_strfmt
 * and snprintf, compare bytes. The conversion is chosen from the
 * supported subset only; snprintf supports a superset.
 *
 * Host gcc is LP64: int is 32 bits, so an int argument of -1 prints
 * through snprintf as "-1"/"ffffffff..." using 32-bit semantics, while
 * atma_strfmt is a 16-bit formatter by contract. To keep one truth on
 * both sides, the differential always passes the value through the
 * 16-bit view explicitly: (i16)v for %d, (u16)(i16)v (the same bits,
 * unsigned-reinterpreted) for %u/%x. That is also exactly how the zxn
 * build receives these arguments. */
static void check_differential(u16 v, u8 width, char conv)
{
    char fmt[8];
    char mine[32];
    char theirs[32];

    fmt[0] = '%';
    {
        char *p = fmt + 1;
        if (width) {
            /* snprintf needs the explicit 0 flag for zero fill. */
            *p++ = '0';
            if (width >= 10) *p++ = (char)('0' + width / 10);
            *p++ = (char)('0' + width % 10);
        }
        *p++ = conv;
        *p = '\0';
    }

    if (conv == 'd') {
        atma_strfmt(mine, sizeof mine, fmt, (i16)v);
        snprintf(theirs, sizeof theirs, fmt, (i16)v);
    } else {
        atma_strfmt(mine, sizeof mine, fmt, (u16)v);
        snprintf(theirs, sizeof theirs, fmt, (unsigned)(u16)v);
    }
    CHECK_STR(mine, theirs);
}

static void test_differential_against_snprintf(void)
{
    u16 state = 0x2A;                /* seed fixed: reproducible runs */
    int i;

    for (i = 0; i < 300; ++i) {
        u16 v = xorshift16(&state);
        static const char convs[3] = { 'u', 'x', 'd' };
        char conv = convs[i % 3];
        /* Widths 0, 2, 5 round-robin; covers pad and no-pad. */
        static const u8 widths[3] = { 0, 2, 5 };
        u8 width = widths[i % 3];

        check_differential(v, width, conv);
    }
}

/* ------------------------------------------------------------------ */
/* atma_logf: formats through the shared line buffer into the sink      */
/* ------------------------------------------------------------------ */

/* Test sink: engine.c is not linked (it owns the run loop and the
 * platform seam), so the test provides the two symbols strfmt.c needs.
 * atma_log_backend captures the pointer; atma_log is the core's
 * forwarder, mirrored here verbatim from engine.c. Capturing lets
 * CHECK_STR compare what logf formatted. */
static const char *last_logged;

void atma_log_backend(const char *msg)
{
    last_logged = msg;
}

void atma_log(const char *msg)
{
    atma_log_backend(msg);
}

static void test_logf_formats_into_the_sink(void)
{
    atma_logf("lives %d, score %05u", 3, 133u);
    CHECK_STR(last_logged, "lives 3, score 00133");

    atma_logf("%s%x", "power-", 0xBEEFu);
    CHECK_STR(last_logged, "power-beef");

    /* Long input: truncation at 95 chars + NUL, nothing overruns. */
    atma_logf("%s%s%s%s", "aaaaaaaaaa", "aaaaaaaaaa", "aaaaaaaaaa",
              "aaaaaaaaaa");
    CHECK(strlen(last_logged) <= 95);
}

/* ------------------------------------------------------------------ */

int main(void)
{
    test_plain_text_passes_through();
    test_decimal_signed();
    test_min_int_is_the_special_value();
    test_unsigned_and_hex();
    test_zero_fill_width();
    test_strings_chars_percent();
    test_empty_format();
    test_unknown_conversion_is_literal();
    test_trailing_percent_is_literal();
    test_truncation_terminates_and_counts();
    test_promotion_of_small_types();
    test_differential_against_snprintf();
    test_logf_formats_into_the_sink();
    TEST_MAIN_END();
}
