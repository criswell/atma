/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

/**
 * \file test_harness.h
 * \brief Minimal assertion harness for the host-side unit tests.
 *
 * Deliberately not a framework: no dependencies, no discovery, no
 * mocking. A test file is a program whose main() calls test functions
 * and ends with TEST_MAIN_END(); a nonzero exit code is the only
 * signal CI needs. CHECK records a failure and keeps going, so one
 * bad function reports every broken behavior in a single run.
 *
 * Counters are plain globals, not statics, because all test files in
 * one binary share the totals. This header is included exactly once
 * per test program (tests/Makefile compiles one amalgamated TU, or
 * each file defines its own main; here: one TU per test file with a
 * shared link is avoided on purpose).
 */

#ifndef ATMA_TEST_HARNESS_H
#define ATMA_TEST_HARNESS_H

#include <stdio.h>
#include <string.h>

static int harness_checks;
static int harness_failed;

/** Record one assertion. Failure keeps going: report everything once. */
#define CHECK(cond)                                                       \
    do {                                                                  \
        ++harness_checks;                                                 \
        if (!(cond)) {                                                    \
            ++harness_failed;                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n",                           \
                    __FILE__, __LINE__, #cond);                           \
        }                                                                 \
    } while (0)

/** CHECK for string equality, printing both sides (the useful case). */
#define CHECK_STR(got, want)                                              \
    do {                                                                  \
        const char *got_ = (got);                                         \
        const char *want_ = (want);                                       \
        ++harness_checks;                                                 \
        if (strcmp(got_, want_) != 0) {                                   \
            ++harness_failed;                                             \
            fprintf(stderr, "FAIL %s:%d: %s == \"%s\" (want \"%s\")\n",   \
                    __FILE__, __LINE__, #got, got_, want_);               \
        }                                                                 \
    } while (0)

/** Last line of a test file's main(): exit code is the CI signal. */
#define TEST_MAIN_END()                                                   \
    do {                                                                  \
        printf("%s: %d checks, %d failed\n", __FILE__,                    \
               harness_checks, harness_failed);                          \
        return harness_failed ? 1 : 0;                                    \
    } while (0)

#endif
