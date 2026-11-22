/*
 * Host tests for products/breath/main/breath_persist.c.
 *
 * Contract under test: system contract 7.2 runtime records and section 11 Slice D, with amendment U9. The suite
 * covers the explicit field layout of the filter, fault-list, and latch records; the record caps; version, length,
 * and checksum rejection; filter accounting (used = lifetime - baseline, clamped), replacement-baseline round-trip,
 * and 0.1 h display units; 32-bit generation and sequence wrap; the 15-minute / four-per-hour routine commit gate;
 * newest-first last-ten fault ordering; and the malformed latch mapping to latch_unreadable.
 *
 * Defect it detects: a decoder that accepts a stale schema, a truncated record, or a damaged byte; a used-hours
 * figure that silently becomes zero or wraps after a large lifetime; a replacement reset that does not survive
 * re-encoding; a checkpoint gate that writes on every blower transition, more than four times an hour, or never
 * after a 64-bit wrap; a fault ring that reorders entries; and a malformed latch that reads as clear.
 *
 * Why no stronger test covers it: NVS, flash endurance, and power-loss timing cannot be exercised from the host.
 * This suite proves the bytes and the decisions the store task writes and reads. Real NVS wear and interrupted
 * commits remain device checks.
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

/** Builds one fault entry with a sequence and a code. */
static breath_fault_entry_t fault_entry(uint32_t seq, breath_fault_code_t code)
{
    breath_fault_entry_t e = {
        .seq = seq,
        .code = code,
        .boot_id = 0x11223344u,
        .uptime_s = 3600u,
        .mode = BREATH_MODE_AUTO,
        .target_c = 45,
        .chamber_dc = 401,
        .element_dc = 512,
        .chamber_ok = true,
        .element_ok = true,
        .heater_on = true,
        .blower_on = true,
        .measurement_count = 1,
    };
    strcpy(e.measurements[0].name, "ch_rise");
    e.measurements[0].value = 0.75;
    e.measurements[0].valid = true;
    return e;
}

static void test_filter_golden_and_roundtrip(void)
{
    breath_filter_record_t r = filter_record(7200u, 3600u); /**< Record: one hour used. */
    breath_filter_record_t d;                               /**< Decoded record. */
    uint8_t b[64];                                          /**< Encoded bytes. */
    size_t n;                                               /**< Encoded length. */

    n = breath_filter_encode(&r, b, sizeof(b));
    CHECK(n == 25);
    CHECK(n <= BREATH_RECORD_FILTER_MAX);
    /* Explicit little-endian layout, independent of struct padding. */
    CHECK(b[0] == BREATH_RECORD_VERSION);
    CHECK(b[1] == 7 && b[2] == 0 && b[3] == 0 && b[4] == 0);
    CHECK(b[5] == 0x20 && b[6] == 0x1C);             /* 7200 s. */
    CHECK(b[13] == 0x10 && b[14] == 0x0E);           /* 3600 s. */
    memset(&d, 0, sizeof(d));
    CHECK(breath_filter_decode(b, n, &d) == BREATH_DECODE_OK);
    CHECK(d.version == BREATH_RECORD_VERSION && d.generation == 7);
    CHECK(d.lifetime_s == 7200u && d.baseline_s == 3600u);
    CHECK(d.used_s == 3600u);
    /* 0.1 h display resolution: one hour used is ten display units. */
    CHECK(d.used_s / 360u == 10u);
    CHECK(breath_filter_encode(&r, b, 24) == 0); /* No short buffer. */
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

static void test_reset_baseline_roundtrip(void)
{
    breath_filter_record_t r = filter_record(50000u, 10000u); /**< Record before reset. */
    breath_filter_record_t d;                                /**< Decode target. */
    uint8_t b[64];                                           /**< Encoded bytes. */
    size_t n;                                                /**< Encoded length. */

    n = breath_filter_encode(&r, b, sizeof(b));
    CHECK(breath_filter_decode(b, n, &d) == BREATH_DECODE_OK && d.used_s == 40000u);
    /* filter_reset commits the current lifetime as the new baseline, as one record. */
    d.baseline_s = d.lifetime_s;
    d.used_s = 0;
    d.generation += 1;
    n = breath_filter_encode(&d, b, sizeof(b));
    CHECK(n == 25);
    memset(&d, 0, sizeof(d));
    CHECK(breath_filter_decode(b, n, &d) == BREATH_DECODE_OK);
    CHECK(d.baseline_s == 50000u && d.lifetime_s == 50000u && d.used_s == 0);
    CHECK(d.generation == 8);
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

static void test_faults_ordering_and_wrap(void)
{
    breath_faults_record_t r; /**< Fault list with ten newest-first entries. */
    breath_faults_record_t d; /**< Decoded list. */
    uint8_t b[BREATH_RECORD_FAULTS_MAX]; /**< Encoded bytes. */
    size_t n;                /**< Encoded length. */
    int i;                   /**< Entry index. */

    memset(&r, 0, sizeof(r));
    r.version = BREATH_RECORD_VERSION;
    r.sequence = 100;
    r.count = BREATH_FAULT_HISTORY_MAX;
    for (i = 0; i < BREATH_FAULT_HISTORY_MAX; i++) {
        r.entries[i] = fault_entry(100u - (uint32_t)i, i == 0 ? BREATH_FAULT_CUTOFF : BREATH_FAULT_STALE);
    }
    n = breath_faults_encode(&r, b, sizeof(b));
    CHECK(n > 0);
    CHECK(n <= BREATH_RECORD_FAULTS_MAX);
    CHECK(n == 6 + 10 * 97 + 4);
    memset(&d, 0, sizeof(d));
    CHECK(breath_faults_decode(b, n, &d) == BREATH_DECODE_OK);
    CHECK(d.count == 10 && d.sequence == 100);
    for (i = 0; i < BREATH_FAULT_HISTORY_MAX; i++) {
        CHECK(d.entries[i].seq == 100u - (uint32_t)i); /* Newest first, order preserved. */
    }
    CHECK(d.entries[0].code == BREATH_FAULT_CUTOFF);
    CHECK(d.entries[0].boot_id == 0x11223344u && d.entries[0].uptime_s == 3600u);
    CHECK(d.entries[0].target_c == 45 && d.entries[0].chamber_dc == 401 && d.entries[0].element_dc == 512);
    CHECK(d.entries[0].chamber_ok && d.entries[0].element_ok && d.entries[0].heater_on && d.entries[0].blower_on);
    CHECK(d.entries[0].mode == BREATH_MODE_AUTO);
    CHECK(strcmp(d.entries[0].measurements[0].name, "ch_rise") == 0);
    CHECK(d.entries[0].measurements[0].value == 0.75 && d.entries[0].measurements[0].valid);

    /* Sequence wrap: 0xFFFFFFFF is followed by 0 in the newest-first list. */
    memset(&r, 0, sizeof(r));
    r.version = BREATH_RECORD_VERSION;
    r.sequence = 0;
    r.count = 2;
    r.entries[0] = fault_entry(0u, BREATH_FAULT_OVERTEMP);
    r.entries[1] = fault_entry(UINT32_MAX, BREATH_FAULT_DRIVER);
    n = breath_faults_encode(&r, b, sizeof(b));
    CHECK(breath_faults_decode(b, n, &d) == BREATH_DECODE_OK);
    CHECK(d.entries[0].seq == 0u && d.entries[1].seq == UINT32_MAX);
    /* An empty list is one valid record. */
    r.count = 0;
    n = breath_faults_encode(&r, b, sizeof(b));
    CHECK(n == 10);
    CHECK(breath_faults_decode(b, n, &d) == BREATH_DECODE_OK && d.count == 0);
}

static void test_faults_rejects(void)
{
    breath_faults_record_t r; /**< Source list. */
    breath_faults_record_t d; /**< Decode target. */
    uint8_t b[BREATH_RECORD_FAULTS_MAX + 8]; /**< Encoded bytes. */
    uint8_t m[BREATH_RECORD_FAULTS_MAX + 8]; /**< Damage copy. */
    size_t n;                 /**< Encoded length. */
    int i;                    /**< Entry index. */

    memset(&r, 0, sizeof(r));
    r.version = BREATH_RECORD_VERSION;
    r.sequence = 5;
    r.count = 2;
    r.entries[0] = fault_entry(5u, BREATH_FAULT_WELDED);
    r.entries[1] = fault_entry(4u, BREATH_FAULT_DRIVER);
    n = breath_faults_encode(&r, b, sizeof(b));
    CHECK(n > 0);
    CHECK(breath_faults_decode(b, 0, &d) == BREATH_DECODE_ABSENT);
    CHECK(breath_faults_decode(b, 9, &d) == BREATH_DECODE_BAD_LENGTH);
    CHECK(breath_faults_decode(b, n - 1, &d) == BREATH_DECODE_BAD_LENGTH);
    CHECK(breath_faults_decode(b, n + 1, &d) == BREATH_DECODE_BAD_LENGTH);
    memcpy(m, b, n);
    m[0] = 9;
    CHECK(breath_faults_decode(m, n, &d) == BREATH_DECODE_BAD_VERSION);
    for (i = 1; i < (int)n; i++) {
        if (i == 5) {
            continue; /* The count byte changes the expected length instead. */
        }
        memcpy(m, b, n);
        m[i] ^= 0x80;
        CHECK(breath_faults_decode(m, n, &d) == BREATH_DECODE_BAD_CHECKSUM);
    }
    /* Eleven entries cannot be persisted, and a bad code or mode fails closed. */
    r.count = 11;
    CHECK(breath_faults_encode(&r, b, sizeof(b)) == 0);
    r.count = 1;
    r.entries[0].code = (breath_fault_code_t)BREATH_FAULT_COUNT;
    CHECK(breath_faults_encode(&r, b, sizeof(b)) == 0);
    r.entries[0] = fault_entry(5u, BREATH_FAULT_CUTOFF);
    r.entries[0].mode = (breath_mode_t)99;
    CHECK(breath_faults_encode(&r, b, sizeof(b)) == 0);
}

static void test_latch_roundtrip_and_unreadable(void)
{
    breath_latch_record_t r = {.version = BREATH_RECORD_VERSION, .code = BREATH_FAULT_CUTOFF,
                                .sequence = 41u, .valid = true}; /**< Latched fault. */
    breath_latch_record_t d; /**< Decode target. */
    uint8_t b[64];           /**< Encoded bytes. */
    uint8_t m[64];           /**< Damage copy. */
    size_t n;                /**< Encoded length. */

    n = breath_latch_encode(&r, b, sizeof(b));
    CHECK(n == 10);
    CHECK(n <= BREATH_RECORD_LATCH_MAX);
    CHECK(breath_latch_decode(b, n, &d) == BREATH_DECODE_OK);
    CHECK(d.valid && d.code == BREATH_FAULT_CUTOFF && d.sequence == 41 && d.version == BREATH_RECORD_VERSION);
    /* A clear latch is code NONE; the sequence stays for deduplication. */
    r.code = BREATH_FAULT_CODE_NONE;
    CHECK(breath_latch_encode(&r, b, sizeof(b)) == 10);
    CHECK(breath_latch_decode(b, n, &d) == BREATH_DECODE_OK && d.valid && d.code == BREATH_FAULT_CODE_NONE);

    /* Any malformed non-empty record maps to latch_unreadable with valid false (amendment U9). */
    r.code = BREATH_FAULT_WELDED;
    n = breath_latch_encode(&r, b, sizeof(b));
    memset(&d, 0, sizeof(d));
    CHECK(breath_latch_decode(b, 0, &d) == BREATH_DECODE_ABSENT && !d.valid);
    CHECK(breath_latch_decode(b, n - 1, &d) == BREATH_DECODE_BAD_LENGTH);
    CHECK(!d.valid && d.code == BREATH_FAULT_LATCH_UNREADABLE);
    memcpy(m, b, n);
    m[0] = 3;
    CHECK(breath_latch_decode(m, n, &d) == BREATH_DECODE_BAD_VERSION);
    CHECK(!d.valid && d.code == BREATH_FAULT_LATCH_UNREADABLE);
    memcpy(m, b, n);
    m[3] ^= 0x04;
    CHECK(breath_latch_decode(m, n, &d) == BREATH_DECODE_BAD_CHECKSUM);
    CHECK(!d.valid && d.code == BREATH_FAULT_LATCH_UNREADABLE);
    /* An invalid code cannot be encoded at all. */
    r.code = (breath_fault_code_t)BREATH_FAULT_COUNT;
    CHECK(breath_latch_encode(&r, b, sizeof(b)) == 0);
}

int main(void)
{
    RUN(test_filter_golden_and_roundtrip);
    RUN(test_filter_rejects);
    RUN(test_filter_accounting_and_wrap);
    RUN(test_reset_baseline_roundtrip);
    RUN(test_commit_rate);
    RUN(test_faults_ordering_and_wrap);
    RUN(test_faults_rejects);
    RUN(test_latch_roundtrip_and_unreadable);
    REPORT();
}
