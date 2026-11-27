/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for the filter codec of products/breath/main/breath_persist.c.
 *
 * Contract under test: system contract 7.2 and section 11 Slice D. The filter record is an explicit 25-byte
 * little-endian layout with schema version, generation, lifetime seconds, replacement baseline, and CRC-32. The suite
 * covers version, length, and checksum rejection, usage accounting (used = lifetime - baseline, clamped), 64-bit
 * counters, and the 900 s commit gate. The stored bytes and the NVS adapter run in test_breath_filter.c.
 *
 * Defect it detects: a decoder that accepts a stale schema, a truncated record, or a damaged byte; a used-seconds
 * figure that silently becomes zero or wraps after a large lifetime; a gate that writes on every blower transition,
 * more often than once per 900 s, or never after a 64-bit wrap.
 *
 * Why no stronger test covers it: NVS, flash endurance, and power-loss timing cannot be exercised from the host. The
 * save/load rules and the byte-exact golden record run in test_breath_filter.c over the NVS stub; real NVS wear
 * remains a device check.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_persist.h"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int _before = g_fail; fn(); printf("%s %s\n", g_fail == _before ? "ok  " : "FAIL", #fn); } while (0)
#define REPORT() do { printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail ? 1 : 0; } while (0)

/** Builds a filter record with the given totals. */
static breath_filter_record_t filter_record(uint64_t lifetime_s, uint64_t baseline_s)
{
    breath_filter_record_t r = {
        .version = BREATH_RECORD_VERSION,
        .generation = 7,
        .lifetime_s = lifetime_s,
        .baseline_s = baseline_s,
    };
    return r;
}

static void test_filter_rejects(void)
{
    breath_filter_record_t r = filter_record(7200u, 3600u); /**< Good record. */
    breath_filter_record_t d;                               /**< Decode target. */
    uint8_t good[25];                                       /**< Encoded record. */
    uint8_t m[25];                                          /**< Damaged copy. */
    size_t i;                                               /**< Byte index. */

    CHECK(breath_filter_encode(&r, good, sizeof(good)) == sizeof(good));
    CHECK(breath_filter_decode(good, 0, &d) == BREATH_DECODE_ABSENT);
    CHECK(breath_filter_decode(good, 24, &d) == BREATH_DECODE_BAD_LENGTH);
    CHECK(breath_filter_decode(good, 26, &d) == BREATH_DECODE_BAD_LENGTH);
    memcpy(m, good, sizeof(m));
    m[0] = 2;
    CHECK(breath_filter_decode(m, sizeof(m), &d) == BREATH_DECODE_BAD_VERSION);
    for (i = 1; i < sizeof(good); i++) {
        memcpy(m, good, sizeof(m));
        m[i] ^= 0x01;
        CHECK(breath_filter_decode(m, sizeof(m), &d) == BREATH_DECODE_BAD_CHECKSUM);
    }
}

static void test_filter_accounting_and_wrap(void)
{
    breath_filter_record_t r = filter_record(UINT64_MAX - 10u, 0u); /**< Lifetime near the 64-bit end. */
    breath_filter_record_t d;                                       /**< Decoded record. */
    uint8_t b[64];                                                  /**< Encoded bytes. */
    size_t n;                                                       /**< Encoded length. */

    n = breath_filter_encode(&r, b, sizeof(b));
    CHECK(breath_filter_decode(b, n, &d) == BREATH_DECODE_OK);
    CHECK(d.used_s == UINT64_MAX - 10u);
    /* A baseline ahead of the lifetime never underflows to a huge usage. */
    r = filter_record(100u, 200u);
    n = breath_filter_encode(&r, b, sizeof(b));
    CHECK(breath_filter_decode(b, n, &d) == BREATH_DECODE_OK);
    CHECK(d.used_s == 0);
    /* Generation and lifetime are full 32- and 64-bit counters. */
    r = filter_record(0x100000001u, 1u);
    r.generation = UINT32_MAX;
    n = breath_filter_encode(&r, b, sizeof(b));
    CHECK(breath_filter_decode(b, n, &d) == BREATH_DECODE_OK);
    CHECK(d.generation == UINT32_MAX && d.lifetime_s == 0x100000001u && d.used_s == 0x100000000u);
}

static void test_commit_rate(void)
{
    uint64_t last = 0;    /**< Simulated last commit. */
    uint64_t commits[8];  /**< Commit times of one hour. */
    int n = 0;            /**< Commit count. */
    bool due = false;     /**< Gate state. */
    uint64_t t;           /**< Simulated time. */

    CHECK(!breath_filter_commit_due(0, 0));
    CHECK(!breath_filter_commit_due(899, 0));
    CHECK(breath_filter_commit_due(900, 0));
    /* Simulate a blower transition every second for one hour: only four commits fit. */
    for (t = 0; t < 3600u; t++) {
        due = breath_filter_commit_due(t, last);
        if (t == 0 || due) {
            CHECK(n < 8);
            if (n < 8) {
                commits[n++] = t;
            }
            last = t;
        }
    }
    CHECK(n == 4);
    CHECK(commits[0] == 0 && commits[1] == 900 && commits[2] == 1800 && commits[3] == 2700);
    /* A 64-bit wrap is due rather than frozen forever. */
    CHECK(breath_filter_commit_due(1000, UINT64_MAX - 100u));
    CHECK(!breath_filter_commit_due(UINT64_MAX, UINT64_MAX - 899u));
}

int main(void)
{
    RUN(test_filter_rejects);
    RUN(test_filter_accounting_and_wrap);
    RUN(test_commit_rate);
    REPORT();
}
