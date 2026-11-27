/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/* Host tests for pwr_history.c: the one-second ring of 60 deciwatt entries behind GET /api/power/history.
 * Contract: products/pwr/API.md says the route holds 0 to 60 entries, oldest first, one per second, in watts with
 * 0.1 W resolution, and null for a second without a fresh valid reading; the array is empty right after boot and
 * grows by one entry per second.
 * Defect: a ring that appends in the wrong order, that drops or duplicates an entry at the wrap, that fills skipped
 * seconds with the last value, that keeps a backlog after a gap longer than the ring, or that stores a stale,
 * negative, non-finite, or overflowing reading would pass a test that checks only the newest value.
 * No stronger test exists here: the record cadence of the owner task, the snapshot lock, and the HTTP body need
 * ESP-IDF and a device. The pure ring is the whole contract of this file. */
#include <math.h>

#include "pwr_history.h"
#include "pwr_test.h"

/* Invariant: entries are oldest first, in deciwatts. Defect it catches: a ring that returns newest first or repeats
 * one slot. No other suite calls pwr_history_copy, so nothing else covers the order. */
static void test_order_oldest_first(void)
{
    pwr_history_t h;
    uint16_t out[PWR_HISTORY_LEN];

    pwr_history_init(&h, 0);
    CHECK(pwr_history_copy(&h, out, PWR_HISTORY_LEN) == 0);
    pwr_history_record(&h, 0, true, 1.0);
    pwr_history_record(&h, 1000000, true, 2.5);
    pwr_history_record(&h, 2000000, true, 12.3);
    CHECK(pwr_history_copy(&h, out, PWR_HISTORY_LEN) == 3);
    CHECK(out[0] == 10);
    CHECK(out[1] == 25);
    CHECK(out[2] == 123);
}

/* Invariant: one entry per whole second. Defect it catches: a call that appends on every owner iteration, which would
 * turn 100 ms iterations into a ring of 60 covering 6 s. No other suite drives the record cadence. */
static void test_one_entry_per_second(void)
{
    pwr_history_t h;
    uint16_t out[PWR_HISTORY_LEN];

    pwr_history_init(&h, 0);
    pwr_history_record(&h, 0, true, 5.0);
    pwr_history_record(&h, 500000, true, 6.0);
    CHECK(pwr_history_copy(&h, out, PWR_HISTORY_LEN) == 1);
    CHECK(out[0] == 50);
}

/* Invariant: skipped seconds are the literal null marker 65535 and the reading second holds the value. Defect it
 * catches: a ring that repeats the last value over a gap, which would invent readings that the meter never produced.
 * Why no stronger test: the HTTP body is serialized from this same copy, and no other test supplies a multi-second gap
 * with a non-null reading on both sides. */
static void test_skipped_seconds_are_null(void)
{
    pwr_history_t h;
    uint16_t out[PWR_HISTORY_LEN];

    pwr_history_init(&h, 0);
    pwr_history_record(&h, 0, true, 5.0);
    pwr_history_record(&h, 3000000, true, 7.0);
    CHECK(pwr_history_copy(&h, out, PWR_HISTORY_LEN) == 4);
    CHECK(out[0] == 50);
    CHECK(out[1] == 65535);                                  /* Literal null marker of the wire ring. */
    CHECK(out[2] == 65535);
    CHECK(out[3] == 70);
}

/* Invariant: the ring holds the newest 60 entries and drops the oldest. Defect it catches: a wrap that drops the
 * newest entry or overwrites the wrong slot, which shows a stale graph. No other test crosses the capacity. */
static void test_wrap_keeps_newest_60(void)
{
    pwr_history_t h;
    uint16_t out[PWR_HISTORY_LEN];
    int i;
    size_t j;

    pwr_history_init(&h, 0);
    for (i = 0; i <= 60; i++) {
        pwr_history_record(&h, (int64_t)i * 1000000, true, (double)i);
    }
    CHECK(pwr_history_copy(&h, out, PWR_HISTORY_LEN) == 60);
    for (j = 0; j < PWR_HISTORY_LEN; j++) {
        CHECK(out[j] == (uint16_t)((j + 1u) * 10u));
    }
    CHECK(out[0] == 10);
    CHECK(out[59] == 600);
}

/* Invariant: a gap longer than 60 s fills the ring with null and keeps the newest value last, and the following
 * second adds exactly one entry, so the ring never catches up in bursts. Defect it catches: a ring that keeps an old
 * reading over the gap, that puts the newest value anywhere but last, or a next-due time that makes the next call
 * append more than one entry, or an uncapped catch-up that appends one entry per missed second (the ring looks the
 * same afterwards, so only the returned append count shows the extra work).
 * Why no stronger test covers it: the owner calls this once per meter pass; the count is its only observable cost. */
static void test_gap_longer_than_ring(void)
{
    pwr_history_t h;
    uint16_t out[PWR_HISTORY_LEN];
    size_t i;

    pwr_history_init(&h, 0);
    CHECK(pwr_history_record(&h, 0, true, 1.0) == 1);
    CHECK(pwr_history_record(&h, 100000000, true, 2.0) == 60); /* A 100 s gap costs 60 appends, not 100. */
    CHECK(pwr_history_copy(&h, out, PWR_HISTORY_LEN) == 60);
    for (i = 0; i + 1u < PWR_HISTORY_LEN; i++) {
        CHECK(out[i] == 65535);                              /* Literal null marker of the wire ring. */
    }
    CHECK(out[59] == 20);
    /* The capped call leaves no backlog: the next second adds exactly one entry. */
    CHECK(pwr_history_record(&h, 101000000, true, 3.0) == 1);
    CHECK(pwr_history_copy(&h, out, PWR_HISTORY_LEN) == 60);
    CHECK(out[58] == 20);
    CHECK(out[59] == 30);
}

/* Invariant: a reading above 6553.4 W clamps to 65534, and 0.1 W resolution holds. Defect it catches: a cast that
 * wraps to a small number or hits the 0xFFFF null marker. No other suite covers the encode boundary. */
static void test_clamp_and_resolution(void)
{
    pwr_history_t h;
    uint16_t out[PWR_HISTORY_LEN];

    pwr_history_init(&h, 0);
    pwr_history_record(&h, 0, true, 70000.0);
    pwr_history_record(&h, 1000000, true, 6553.4);
    pwr_history_record(&h, 2000000, true, 0.0);
    pwr_history_record(&h, 3000000, true, 12.3);
    CHECK(pwr_history_copy(&h, out, PWR_HISTORY_LEN) == 4);
    CHECK(out[0] == 65534);
    CHECK(out[1] == 65534);
    CHECK(out[2] == 0);
    CHECK(out[3] == 123);
}

/* Invariant: a stale, negative, or non-finite reading is the literal null marker 65535, never a number. Defect it
 * catches: a value that reaches the ring as 0 or a clamped positive, which the graph would show as real power.
 * Why no stronger test: no other test supplies a non-finite or negative reading, and the owner's freshness flag is not
 * reachable on the host. */
static void test_invalid_values_are_null(void)
{
    pwr_history_t h;
    uint16_t out[PWR_HISTORY_LEN];

    pwr_history_init(&h, 0);
    pwr_history_record(&h, 0, false, 5.0);
    pwr_history_record(&h, 1000000, true, -1.0);
    pwr_history_record(&h, 2000000, true, INFINITY);
    pwr_history_record(&h, 3000000, true, NAN);
    CHECK(pwr_history_copy(&h, out, PWR_HISTORY_LEN) == 4);
    CHECK(out[0] == 65535);                                  /* Literal null marker of the wire ring. */
    CHECK(out[1] == 65535);
    CHECK(out[2] == 65535);
    CHECK(out[3] == 65535);
}

int main(void)
{
    RUN(test_order_oldest_first);
    RUN(test_one_entry_per_second);
    RUN(test_skipped_seconds_are_null);
    RUN(test_wrap_keeps_newest_60);
    RUN(test_gap_longer_than_ring);
    RUN(test_clamp_and_resolution);
    RUN(test_invalid_values_are_null);
    REPORT();
}
