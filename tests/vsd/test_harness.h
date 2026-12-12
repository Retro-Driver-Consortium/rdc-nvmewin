/*
 * test_harness.h - the check helper of the host suite (test_vsd_list.c):
 * CHECK(cond, what) counts a check and prints a failure with its file and
 * line. Header-only, C89; the suite prints its summary and returns the
 * failure count from main.
 *
 * Copyright (c) 2026 Retro Driver Consortium. Original author: Yeo Kheng Meng.
 * SPDX-License-Identifier: BSD-3-Clause; see LICENSE at the top of the repository.
 * After xHCI98 3.6.0.0's test/test_harness.h (https://github.com/yeokm1/xhci98,
 * commit 044021d0178de83f8c6b0818bc3aa1ecc10cc2f5), its CHECK alone.
 */

#ifndef NVMEWIN_TEST_HARNESS_H
#define NVMEWIN_TEST_HARNESS_H

#include <stdio.h>

static int failures;
static int checks;

#define CHECK(cond, what) \
    check_impl(((cond) != 0), (what), __FILE__, __LINE__)

static void check_impl(int cond, const char *what, const char *file,
                       int line)
{
    checks++;
    if (!cond) {
        failures++;
        printf("FAIL %s:%d: %s\n", file, line, what);
    }
}

#endif
