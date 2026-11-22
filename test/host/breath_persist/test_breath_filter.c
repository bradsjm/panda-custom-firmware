/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for the synchronous filter store (products/breath/main/breath_store.c) and the filter rules of
 * products/breath/main/breath_persist.c, over the in-memory NVS stub.
 *
 * Contract under test: system contract 7.2 and section 11 Slice D. The filter record is the only persisted heater
 * record: namespace "breath", key "filter", 25 bytes. A missing key is zero usage; any other read or decode error
 * is unknown usage with persist_ok false. Usage is counted in owner RAM and checkpointed only while the owner is
 * disabled, the heater is off, and the postrun finished, at most once per 900 s. A failed save keeps the record
 * dirty and waits another interval. Filter reset is admitted only when disabled idle, commits first, and installs
 * the new baseline only after ESP_OK. Filter errors never inhibit heating. The old keys "latch" and "faults" are
 * never read, written, or erased.
 *
 * Defect it detects: a store that returns success without a commit; a decode error that silently becomes zero
 * usage; a checkpoint while enabled, while heating, or during the postrun; a retry that ignores the 900 s gate; a
 * reset that installs the baseline before the save; and any accidental access to the removed persistence keys or
 * the stock "app_nvs" namespace.
 *
 * Why no stronger test covers it: the stub records keys and bytes, not flash behavior. Real NVS power loss, wear,
 * and the blocking time of the flash write in the owner task remain device checks. The owner call sites are in
 * breath_control.c; this suite proves the production store and the production rule functions that it calls.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_persist.h"
#include "breath_store.h"
#include "nvs.h"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define RUN(fn) do { int _before = g_fail; fn(); printf("%s %s\n", g_fail == _before ? "ok  " : "FAIL", #fn); } while (0)
#define REPORT() do { printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail ? 1 : 0; } while (0)

/** Builds a filter record with the given totals. */
static breath_filter_record_t filter_record(uint64_t lifetime_s, uint64_t baseline_s, uint32_t generation)
{
    breath_filter_record_t r = {
        .version = BREATH_RECORD_VERSION,
        .generation = generation,
        .lifetime_s = lifetime_s,
        .baseline_s = baseline_s,
        .used_s = lifetime_s > baseline_s ? lifetime_s - baseline_s : 0u,
    };
    return r;
}

/** Returns true when every logged key is the filter key. */
static bool log_is_filter_only(const char log[32][16], int count)
{
    int i; /* Log index. */

    for (i = 0; i < count; i++) {
        if (strcmp(log[i], "filter") != 0) {
            return false;
        }
    }
    return count > 0;
}

/**
 * Contract: save encodes the 25-byte record and commits it; load decodes the same fields and CRC. Defect: a
 * lossy or padded encoding, a save without commit, or a load that drops the generation, lifetime, or baseline.
 * Why no stronger test: the real save and load run here over the NVS stub; only physical flash behavior is beyond
 * the host.
 */
static void test_filter_sync_roundtrip_25_bytes(void)
{
    breath_filter_record_t record = filter_record(7200u, 3600u, 3u); /**< One hour used. */
    breath_filter_record_t loaded;                                   /**< Loaded record. */
    uint8_t raw[64];                                                 /**< Stored bytes. */
    uint8_t golden[25];                                              /**< Expected bytes. */
    size_t n;                                                        /**< Stored length. */
    int i;                                                           /**< Namespace index. */

    fake_nvs_reset();
    CHECK(breath_store_save_filter(&record) == ESP_OK);
    CHECK(fake_nvs_attempt_count == 1 && fake_nvs_write_count == 1);
    n = fake_nvs_read("filter", raw, sizeof(raw));
    CHECK(n == 25);
    CHECK(breath_filter_encode(&record, golden, sizeof(golden)) == 25);
    CHECK(memcmp(raw, golden, 25) == 0);
    memset(&loaded, 0, sizeof(loaded));
    CHECK(breath_store_load_filter(&loaded) == ESP_OK);
    CHECK(loaded.version == BREATH_RECORD_VERSION && loaded.generation == 3u);
    CHECK(loaded.lifetime_s == 7200u && loaded.baseline_s == 3600u && loaded.used_s == 3600u);
    CHECK(fake_nvs_opened_n >= 2);
    for (i = 0; i < fake_nvs_opened_n; i++) {
        CHECK(strcmp(fake_nvs_opened[i], "breath") == 0);
    }
    CHECK(log_is_filter_only(fake_nvs_read_log, fake_nvs_read_log_n));
    CHECK(log_is_filter_only(fake_nvs_write_log, fake_nvs_write_log_n));
}

/**
 * Contract: a missing key means zero usage; a corrupt record means unknown usage with persist_ok false; a reset is
 * still allowed after an unreadable record and makes usage known again. Defect: a corrupt record that silently
 * resets the lifetime or blocks the reset. Why no stronger test: this drives the real save/load and the real
 * tracker; only real NVS corruption modes are wider.
 */
static void test_filter_missing_zero_corrupt_unknown(void)
{
    breath_filter_record_t record;          /**< Load target. */
    breath_filter_record_t damaged;         /**< Record to damage. */
    breath_filter_record_t reset_record;    /**< Reset record under construction. */
    breath_filter_tracker_t tracker;        /**< Owner filter state. */
    uint8_t bad[25];                        /**< Damaged record. */
    uint8_t raw[64];                        /**< Stored bytes. */

    fake_nvs_reset();
    memset(&record, 0x7F, sizeof(record));
    CHECK(breath_store_load_filter(&record) == ESP_ERR_NVS_NOT_FOUND);
    breath_filter_tracker_init(&tracker, BREATH_FILTER_LOAD_MISSING, &record);
    CHECK(tracker.used_valid && tracker.persist_ok && !tracker.dirty);
    CHECK(tracker.record.lifetime_s == 0u && tracker.record.baseline_s == 0u && tracker.record.used_s == 0u);
    CHECK(tracker.record.version == BREATH_RECORD_VERSION);

    /* One damaged byte: the checksum refuses the stored record, so usage must stay unknown. */
    damaged = filter_record(5000u, 1000u, 2u);
    CHECK(breath_filter_encode(&damaged, bad, sizeof(bad)) == 25);
    bad[10] ^= 0x20u;
    fake_nvs_seed("filter", bad, sizeof(bad));
    CHECK(breath_store_load_filter(&record) != ESP_OK);
    breath_filter_tracker_init(&tracker, BREATH_FILTER_LOAD_UNREADABLE, &record);
    CHECK(!tracker.used_valid && !tracker.persist_ok);
    CHECK(tracker.record.lifetime_s == 0u && tracker.record.baseline_s == 0u);

    /* An unreadable record is never checkpointed: a write would turn unknown usage into zero usage. */
    breath_filter_tracker_account(&tracker, true);
    CHECK(tracker.record.lifetime_s == 1u && tracker.record.used_s == 0u && !tracker.dirty);
    CHECK(!breath_filter_checkpoint_due(&tracker, false, false, false, 100000u));
    CHECK(fake_nvs_write_count == 0);

    /* The operator may reset after an unreadable record. Only a committed save installs the baseline. */
    CHECK(breath_filter_reset_record(&tracker, false, false, false, &reset_record));
    CHECK(reset_record.lifetime_s == 1u && reset_record.baseline_s == 1u && reset_record.used_s == 0u);
    CHECK(breath_store_save_filter(&reset_record) == ESP_OK);
    breath_filter_reset_done(&tracker, &reset_record, true, 2000u);
    CHECK(tracker.used_valid && tracker.persist_ok && !tracker.dirty);
    CHECK(tracker.record.used_s == 0u && tracker.record.baseline_s == 1u);
    CHECK(fake_nvs_read("filter", raw, sizeof(raw)) == 25);
    CHECK(breath_store_load_filter(&record) == ESP_OK);
    CHECK(record.baseline_s == 1u && record.lifetime_s == 1u && record.used_s == 0u);
}

/**
 * Contract: a failed checkpoint keeps the record dirty, clears persist_ok, and waits another 900 s. Defect: a
 * failure that clears dirty and loses the usage, or a retry on every pass. Why no stronger test: the save failure
 * is injected at the real NVS call; real flash failure timing remains a device check.
 */
static void test_filter_failure_keeps_dirty(void)
{
    breath_filter_tracker_t tracker; /**< Owner filter state. */
    int i;                           /**< Blower second. */

    fake_nvs_reset();
    breath_filter_tracker_init(&tracker, BREATH_FILTER_LOAD_MISSING, NULL);
    for (i = 0; i < 10; i++) {
        breath_filter_tracker_account(&tracker, true);
    }
    CHECK(tracker.record.lifetime_s == 10u && tracker.dirty);
    /* The first attempt is due at 900 s; the write fails. */
    CHECK(breath_filter_checkpoint_due(&tracker, false, false, false, 900u));
    fake_nvs_fail_writes = 1;
    CHECK(breath_store_save_filter(&tracker.record) != ESP_OK);
    breath_filter_checkpoint_done(&tracker, false);
    CHECK(tracker.dirty && !tracker.persist_ok);
    CHECK(fake_nvs_write_count == 0 && fake_nvs_read("filter", (uint8_t[32]){0}, 32) == 0);
    /* The next attempt waits another interval. */
    CHECK(!breath_filter_checkpoint_due(&tracker, false, false, false, 1799u));
    CHECK(breath_filter_checkpoint_due(&tracker, false, false, false, 1800u));
    CHECK(breath_store_save_filter(&tracker.record) == ESP_OK);
    breath_filter_checkpoint_done(&tracker, true);
    CHECK(!tracker.dirty && tracker.persist_ok);
}

/**
 * Contract: filter reset is admitted only when the owner is disabled, the heater is off, and the postrun finished;
 * the save commits before the new baseline is installed. Defect: a reset while running, or a failed save that still
 * moves the baseline and hides the old usage. Why no stronger test: this is the production reset rule and the real
 * save; the command wrapper that returns 503 lives in breath_control.c and is not reachable on the host.
 */
static void test_filter_reset_commits_before_baseline(void)
{
    breath_filter_record_t stored = filter_record(5000u, 1000u, 4u); /**< Pre-reset record. */
    breath_filter_record_t reset_record;                            /**< Reset record under construction. */
    breath_filter_tracker_t tracker;                                /**< Owner filter state. */
    uint8_t raw[64];                                                /**< Stored bytes. */

    fake_nvs_reset();
    CHECK(breath_store_save_filter(&stored) == ESP_OK);
    breath_filter_tracker_init(&tracker, BREATH_FILTER_LOAD_OK, &stored);
    CHECK(tracker.record.used_s == 4000u);

    /* A running owner refuses the reset before any write. */
    CHECK(!breath_filter_reset_record(&tracker, true, false, false, &reset_record));
    CHECK(!breath_filter_reset_record(&tracker, false, true, false, &reset_record));
    CHECK(!breath_filter_reset_record(&tracker, false, false, true, &reset_record));

    CHECK(breath_filter_reset_record(&tracker, false, false, false, &reset_record));
    CHECK(reset_record.lifetime_s == 5000u && reset_record.baseline_s == 5000u && reset_record.used_s == 0u);
    CHECK(reset_record.generation == 5u);
    /* The save fails: the old baseline stays, the record keeps its state, and the stored bytes are unchanged. */
    fake_nvs_fail_writes = 1;
    CHECK(breath_store_save_filter(&reset_record) != ESP_OK);
    breath_filter_reset_done(&tracker, &reset_record, false, 2100u);
    CHECK(!tracker.persist_ok);
    CHECK(tracker.record.baseline_s == 1000u && tracker.record.lifetime_s == 5000u && tracker.record.used_s == 4000u);
    CHECK(tracker.record.generation == 4u);
    CHECK(fake_nvs_read("filter", raw, sizeof(raw)) == 25);
    {
        breath_filter_record_t check; /* Stored record after the failed reset. */

        CHECK(breath_filter_decode(raw, 25, &check) == BREATH_DECODE_OK);
        CHECK(check.baseline_s == 1000u && check.generation == 4u);
    }
    /* Only a successful save installs the baseline. */
    CHECK(breath_store_save_filter(&reset_record) == ESP_OK);
    breath_filter_reset_done(&tracker, &reset_record, true, 2101u);
    CHECK(tracker.persist_ok);
    CHECK(tracker.record.baseline_s == 5000u && tracker.record.used_s == 0u && tracker.record.generation == 5u);
    CHECK(fake_nvs_read("filter", raw, sizeof(raw)) == 25);
    {
        breath_filter_record_t check; /* Stored record after the committed reset. */

        CHECK(breath_filter_decode(raw, 25, &check) == BREATH_DECODE_OK);
        CHECK(check.baseline_s == 5000u && check.lifetime_s == 5000u && check.generation == 5u);
    }
}

/**
 * Contract: a checkpoint happens only when usage is dirty, the owner is disabled, the heater is off, the postrun
 * finished, and 900 s passed since the last attempt. Defect: a save while heating, during the postrun, or on every
 * pass. Why no stronger test: the production rule decides the write and the real store executes it; the 20 ms owner
 * loop that calls it cannot run on the host.
 */
static void test_filter_checkpoint_only_disabled_idle(void)
{
    breath_filter_tracker_t tracker; /**< Owner filter state. */
    int i;                           /**< Blower second. */

    fake_nvs_reset();
    breath_filter_tracker_init(&tracker, BREATH_FILTER_LOAD_MISSING, NULL);
    for (i = 0; i < 5; i++) {
        breath_filter_tracker_account(&tracker, true);
    }
    CHECK(tracker.dirty && tracker.record.lifetime_s == 5u);
    CHECK(!breath_filter_checkpoint_due(&tracker, true, false, false, 900u));   /* enabled */
    CHECK(!breath_filter_checkpoint_due(&tracker, false, true, false, 900u));   /* heater on */
    CHECK(!breath_filter_checkpoint_due(&tracker, false, false, true, 900u));   /* postrun */
    CHECK(!breath_filter_checkpoint_due(&tracker, false, false, false, 899u));  /* gate */
    CHECK(fake_nvs_write_count == 0);
    CHECK(breath_filter_checkpoint_due(&tracker, false, false, false, 900u));
    CHECK(breath_store_save_filter(&tracker.record) == ESP_OK);
    breath_filter_checkpoint_done(&tracker, true);
    CHECK(!tracker.dirty && tracker.persist_ok);
    CHECK(fake_nvs_write_count == 1);
    /* No further write until usage changes and the interval passes again. */
    CHECK(!breath_filter_checkpoint_due(&tracker, false, false, false, 1800u));
    breath_filter_tracker_account(&tracker, true);
    CHECK(!breath_filter_checkpoint_due(&tracker, false, false, false, 1799u));
    CHECK(breath_filter_checkpoint_due(&tracker, false, false, false, 1800u));
}

/**
 * Contract: only key "filter" is read or written; the old "latch" and "faults" keys stay untouched. Defect: leftover
 * fault persistence that reads, erases, or rewrites the removed keys, or an open of "app_nvs". Why no stronger test:
 * the stub logs every call; a device cannot observe the absence of an NVS access more directly.
 */
static void test_no_latch_or_fault_key_access(void)
{
    static const uint8_t latch_bytes[10] = {1u, 7u, 0u, 0u, 0u, 0u, 0xAAu, 0xBBu, 0xCCu, 0xDDu}; /**< Old latch. */
    static const uint8_t faults_bytes[12] = {1u, 0u, 0u, 0u, 0u, 0u, 3u, 3u, 3u, 3u, 3u, 3u};      /**< Old list. */
    breath_filter_record_t record = filter_record(900u, 0u, 1u); /**< Record to save. */
    breath_filter_record_t loaded;                              /**< Load target. */
    breath_filter_tracker_t tracker;                            /**< Owner filter state. */
    breath_filter_record_t reset_record;                        /**< Reset record. */
    uint8_t raw[16];                                            /**< Read-back bytes. */
    int i;                                                      /**< Log index. */

    fake_nvs_reset();
    fake_nvs_seed("latch", latch_bytes, sizeof(latch_bytes));
    fake_nvs_seed("faults", faults_bytes, sizeof(faults_bytes));
    CHECK(breath_store_load_filter(&loaded) == ESP_ERR_NVS_NOT_FOUND);
    CHECK(breath_store_save_filter(&record) == ESP_OK);
    breath_filter_tracker_init(&tracker, BREATH_FILTER_LOAD_MISSING, NULL);
    breath_filter_tracker_account(&tracker, true);
    CHECK(breath_filter_reset_record(&tracker, false, false, false, &reset_record));
    CHECK(breath_store_save_filter(&reset_record) == ESP_OK);
    CHECK(log_is_filter_only(fake_nvs_read_log, fake_nvs_read_log_n));
    CHECK(log_is_filter_only(fake_nvs_write_log, fake_nvs_write_log_n));
    for (i = 0; i < fake_nvs_read_log_n; i++) {
        CHECK(strcmp(fake_nvs_read_log[i], "latch") != 0 && strcmp(fake_nvs_read_log[i], "faults") != 0);
    }
    for (i = 0; i < fake_nvs_write_log_n; i++) {
        CHECK(strcmp(fake_nvs_write_log[i], "latch") != 0 && strcmp(fake_nvs_write_log[i], "faults") != 0);
    }
    for (i = 0; i < fake_nvs_opened_n; i++) {
        CHECK(strcmp(fake_nvs_opened[i], "app_nvs") != 0);
    }
    /* Both old records are byte-identical. */
    CHECK(fake_nvs_read("latch", raw, sizeof(raw)) == sizeof(latch_bytes));
    CHECK(memcmp(raw, latch_bytes, sizeof(latch_bytes)) == 0);
    CHECK(fake_nvs_read("faults", raw, sizeof(raw)) == sizeof(faults_bytes));
    CHECK(memcmp(raw, faults_bytes, sizeof(faults_bytes)) == 0);
}

int main(void)
{
    RUN(test_filter_sync_roundtrip_25_bytes);
    RUN(test_filter_missing_zero_corrupt_unknown);
    RUN(test_filter_failure_keeps_dirty);
    RUN(test_filter_reset_commits_before_baseline);
    RUN(test_filter_checkpoint_only_disabled_idle);
    RUN(test_no_latch_or_fault_key_access);
    REPORT();
}
