/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Shared helpers of the host suites: CHECK counting, a test log, and the owner-loop simulator. */
#pragma once
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Passed and failed check counts of the current test binary. */
static int g_checks, g_fail;

/* Records one check: counts it, and logs the failed expression with its location. */
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
/* Records one floating-point check: counts it, and logs both sides when they differ by more than eps. */
#define CHECK_NEAR(a, b, eps) do { g_checks++; double _a = (a), _b = (b); if (!(fabs(_a - _b) <= (eps))) { g_fail++; printf("FAIL %s:%d: %s ~= %s (%.9g vs %.9g)\n", __FILE__, __LINE__, #a, #b, _a, _b); } } while (0)
/* Names the test that runs, so the progress file can map matrix items to test names. */
#define RUN(fn) do { int _before = g_fail; fn(); printf("%s %s\n", g_fail == _before ? "ok  " : "FAIL", #fn); } while (0)
/* Prints the check totals, and returns nonzero when any check failed. */
#define REPORT() do { printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail ? 1 : 0; } while (0)

/* Converts seconds to microseconds for the owner-loop simulator. */
#define US(sec) ((int64_t)((sec) * 1000000.0))
