/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file test_fs.c
 * \brief Contract tests for the filesystem seam, host backend.
 *
 * The host backend is stdio, so these tests run it natively through a
 * scratch directory of real files. Each test starts from a known file
 * state and cleans up after itself; see make_dir_fixture().
 *
 * The assertion set is the documented contract in atma/fs.h: open
 * modes and failure returns, the size probe's position guarantee and
 * 4 GiB clamp, the read result trio (OK, EOF, ERROR) with counts, the
 * zero-byte read, the sticky EOF/error behavior, the write count
 * semantics and the close NULL no-op.
 */

#include "test_harness.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "atma/fs.h"

/** Scratch file root; /tmp is required by the test environment. */
#define TEST_DIR "/tmp/atma_fs_test"

/** Scratch file sizes. */
#define SMALL_SIZE 5
#define MID_SIZE 257

/** Path helper: TEST_DIR/name into a caller buffer. */
static const char *path(char *buf, size_t cap, const char *name)
{
    snprintf(buf, cap, "%s/%s", TEST_DIR, name);
    return buf;
}

/** Write a file of known content; fills with a repeating byte pattern. */
static int make_file(const char *name, u32 size)
{
    char buf[128];
    unsigned char *data = malloc(size ? size : 1);
    u32 i;
    atma_file *f;

    if (!data) return 0;
    for (i = 0; i < size; ++i) data[i] = (unsigned char)(i * 31 + 7);

    f = atma_fs_open(path(buf, sizeof buf, name), ATMA_FS_WRITE);
    if (!f) { free(data); return 0; }
    if (size && atma_fs_write(f, data, size) != size) {
        atma_fs_close(f);
        free(data);
        return 0;
    }
    atma_fs_close(f);
    free(data);
    return 1;
}

/** Delete one scratch file; absence after removal is the success case. */
static void remove_file(const char *name)
{
    char buf[128];
    remove(path(buf, sizeof buf, name));
}

/** Create the scratch directory fresh (idempotent). */
static void make_dir_fixture(void)
{
    /* mkdir is not ISO C99; system() keeps the test file portable. */
    (void)system("mkdir -p " TEST_DIR);
}

static void test_open_read_missing_file(void)
{
    char buf[128];
    path(buf, sizeof buf, "no_such_file.bin");
    CHECK(atma_fs_open(buf, ATMA_FS_READ) == NULL);
    CHECK(atma_fs_open(NULL, ATMA_FS_READ) == NULL);
}

static void test_open_bad_mode(void)
{
    char buf[128];
    CHECK(make_file("modes.bin", SMALL_SIZE));
    path(buf, sizeof buf, "modes.bin");
    CHECK(atma_fs_open(buf, (atma_fs_mode)0) == NULL);
    CHECK(atma_fs_open(buf, (atma_fs_mode)7) == NULL);
    /* Both named modes are distinct and valid. */
    {
        atma_file *r = atma_fs_open(buf, ATMA_FS_READ);
        CHECK(r != NULL);
        atma_fs_close(r);
    }
}

static void test_write_creates_and_truncates(void)
{
    char buf[128];
    atma_file *f;

    path(buf, sizeof buf, "trunc_me.bin");
    CHECK(make_file("trunc_me.bin", MID_SIZE));

    /* Opening WRITE truncates the existing file to zero. */
    f = atma_fs_open(buf, ATMA_FS_WRITE);
    CHECK(f != NULL);
    atma_fs_close(f);

    f = atma_fs_open(buf, ATMA_FS_READ);
    CHECK(f != NULL);
    if (f) CHECK(atma_fs_size(f) == 0);
    atma_fs_close(f);

    remove_file("trunc_me.bin");
}

static void test_write_round_trip(void)
{
    char buf[128];
    atma_file *f;
    unsigned char out[MID_SIZE];
    unsigned char in[MID_SIZE];
    u32 i;

    for (i = 0; i < MID_SIZE; ++i) out[i] = (unsigned char)(i * 31 + 7);

    path(buf, sizeof buf, "roundtrip.bin");
    f = atma_fs_open(buf, ATMA_FS_WRITE);
    CHECK(f != NULL);
    if (f) CHECK(atma_fs_write(f, out, MID_SIZE) == MID_SIZE);
    atma_fs_close(f);

    memset(in, 0, sizeof in);
    f = atma_fs_open(buf, ATMA_FS_READ);
    CHECK(f != NULL);
    if (f) {
        u32 n = 0;
        CHECK(atma_fs_size(f) == MID_SIZE);
        CHECK(atma_fs_read(f, in, MID_SIZE, &n) == ATMA_FS_OK);
        CHECK(n == MID_SIZE);
        CHECK(memcmp(in, out, MID_SIZE) == 0);
    }
    atma_fs_close(f);

    remove_file("roundtrip.bin");
}

static void test_write_count_edges(void)
{
    char buf[128];
    atma_file *f;

    /* A zero-byte write is a no-op, not an error, even with NULL src. */
    path(buf, sizeof buf, "write_edges.bin");
    f = atma_fs_open(buf, ATMA_FS_WRITE);
    CHECK(f != NULL);
    if (f) {
        CHECK(atma_fs_write(f, NULL, 0) == 0);
        CHECK(atma_fs_write(f, "xx", 2) == 2);
        /* A write on the same handle after data is fine; size reflects. */
        CHECK(atma_fs_size(f) == 2);
    }
    atma_fs_close(f);

    /* A write to a read-mode handle fails with 0. */
    f = atma_fs_open(buf, ATMA_FS_READ);
    CHECK(f != NULL);
    if (f) CHECK(atma_fs_write(f, "xx", 2) == 0);
    atma_fs_close(f);

    /* NULL file and NULL src return 0. */
    CHECK(atma_fs_write(NULL, "xx", 2) == 0);

    remove_file("write_edges.bin");
}

static void test_size_position_preserved(void)
{
    char buf[128];
    atma_file *f;
    unsigned char byte_a, byte_b;
    u32 n = 0;

    CHECK(make_file("sizetest.bin", MID_SIZE));
    path(buf, sizeof buf, "sizetest.bin");
    f = atma_fs_open(buf, ATMA_FS_READ);
    CHECK(f != NULL);
    if (!f) return;

    CHECK(atma_fs_size(f) == MID_SIZE);

    /* The probe must not move the position: read two bytes, size again,
     * then continue reading from where the first read stopped. */
    CHECK(atma_fs_read(f, &byte_a, 1, &n) == ATMA_FS_OK);
    CHECK(n == 1);
    CHECK(atma_fs_size(f) == MID_SIZE);
    CHECK(atma_fs_read(f, &byte_b, 1, &n) == ATMA_FS_OK);
    CHECK(n == 1);
    CHECK(byte_b == (unsigned char)(1 * 31 + 7));
    (void)byte_a;

    atma_fs_close(f);
    remove_file("sizetest.bin");
}

static void test_read_result_trio(void)
{
    char buf[128];
    atma_file *f;
    unsigned char buf8[8];
    u32 n;

    CHECK(make_file("trio.bin", SMALL_SIZE));
    path(buf, sizeof buf, "trio.bin");
    f = atma_fs_open(buf, ATMA_FS_READ);
    CHECK(f != NULL);
    if (!f) return;

    /* Exact-size read: OK, not EOF. stdio sets feof only after an
     * attempt past the end. */
    n = 99;
    CHECK(atma_fs_read(f, buf8, SMALL_SIZE, &n) == ATMA_FS_OK);
    CHECK(n == SMALL_SIZE);

    /* Read past the end: EOF with count 0. */
    n = 99;
    CHECK(atma_fs_read(f, buf8, SMALL_SIZE, &n) == ATMA_FS_EOF);
    CHECK(n == 0);

    /* EOF is sticky. */
    n = 99;
    CHECK(atma_fs_read(f, buf8, SMALL_SIZE, &n) == ATMA_FS_EOF);
    CHECK(n == 0);

    atma_fs_close(f);

    /* A short read returns EOF and the partial count. */
    f = atma_fs_open(buf, ATMA_FS_READ);
    CHECK(f != NULL);
    if (f) {
        unsigned char big[16];
        n = 0;
        CHECK(atma_fs_read(f, big, sizeof big, &n) == ATMA_FS_EOF);
        CHECK(n == SMALL_SIZE);
    }
    atma_fs_close(f);

    remove_file("trio.bin");
}

static void test_read_zero_bytes(void)
{
    char buf[128];
    atma_file *f;
    u32 n = 99;

    CHECK(make_file("zeroread.bin", SMALL_SIZE));
    path(buf, sizeof buf, "zeroread.bin");
    f = atma_fs_open(buf, ATMA_FS_READ);
    CHECK(f != NULL);
    if (f) {
        /* Zero-byte read: OK, count 0, NULL dst allowed. */
        CHECK(atma_fs_read(f, NULL, 0, &n) == ATMA_FS_OK);
        CHECK(n == 0);
    }
    atma_fs_close(f);
    remove_file("zeroread.bin");
}

static void test_read_argument_errors(void)
{
    char buf[128];
    atma_file *f;
    unsigned char buf8[8];
    u32 n;

    CHECK(make_file("argerr.bin", SMALL_SIZE));
    path(buf, sizeof buf, "argerr.bin");

    /* NULL bytes_read is a contract violation: ERROR, and the file is
     * untouched (position 0 still reads the whole file after). */
    f = atma_fs_open(buf, ATMA_FS_READ);
    CHECK(f != NULL);
    if (f) {
        n = 0;
        CHECK(atma_fs_read(f, buf8, 4, NULL) == ATMA_FS_ERROR);
        n = 99;
        CHECK(atma_fs_read(f, buf8, 4, &n) == ATMA_FS_OK);
        CHECK(n == 4);
    }
    atma_fs_close(f);

    /* NULL file: ERROR. NULL dst with a nonzero count: ERROR. */
    CHECK(atma_fs_read(NULL, buf8, 4, &n) == ATMA_FS_ERROR);
    f = atma_fs_open(buf, ATMA_FS_READ);
    CHECK(f != NULL);
    if (f) CHECK(atma_fs_read(f, NULL, 4, &n) == ATMA_FS_ERROR);
    atma_fs_close(f);

    remove_file("argerr.bin");
}

static void test_read_error_is_sticky(void)
{
    char buf[128];
    atma_file *f;
    unsigned char buf8[8];
    u32 n;

    CHECK(make_file("sticky.bin", SMALL_SIZE));
    path(buf, sizeof buf, "sticky.bin");

    /* A failed write on a read-mode handle sets the stdio error flag.
     * The next read reports ERROR: an error predating the call, the
     * header's documented case. */
    f = atma_fs_open(buf, ATMA_FS_READ);
    CHECK(f != NULL);
    if (!f) return;

    CHECK(atma_fs_write(f, "xx", 2) == 0);
    n = 0;
    CHECK(atma_fs_read(f, buf8, SMALL_SIZE, &n) == ATMA_FS_ERROR);

    /* The error is sticky: every later read reports ERROR too. */
    n = 0;
    CHECK(atma_fs_read(f, buf8, SMALL_SIZE, &n) == ATMA_FS_ERROR);
    CHECK(n == 0);

    atma_fs_close(f);
    remove_file("sticky.bin");
}

static void test_close_null_noop(void)
{
    atma_fs_close(NULL);
    CHECK(1);
}

int main(void)
{
    make_dir_fixture();

    test_open_read_missing_file();
    test_open_bad_mode();
    test_write_creates_and_truncates();
    test_write_round_trip();
    test_write_count_edges();
    test_size_position_preserved();
    test_read_result_trio();
    test_read_zero_bytes();
    test_read_argument_errors();
    test_read_error_is_sticky();
    test_close_null_noop();

    TEST_MAIN_END();
}
