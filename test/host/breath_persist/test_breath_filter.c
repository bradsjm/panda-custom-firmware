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
 * is unknown usage with persist_ok false. Usage is counted in owner RAM and checkpointed only while the blower and
 * the heater are off and the postrun finished, at most once per 900 s. A failed save keeps the record dirty and
 * waits another interval. Filter reset is admitted only when the outputs are idle, and a reset whose save fails
 * keeps the old baseline; breath_filter_reset saves before it installs the new baseline. Filter errors
 * never inhibit heating. The stored bytes are compared with an independently specified 25-byte golden record that
 * includes its CRC-32, so a matching encoder defect fails.
 *
 * Defect it detects: a store that returns success without a commit; a layout, field order, or checksum defect in
 * the encoder; an encoder that writes into a destination shorter than the record; a decode error that silently becomes
 * zero usage; a checkpoint while the blower runs, while heating, or during the postrun; a retry that ignores the 900 s
 * gate; and a reset that installs the baseline after a failed save.
 *
 * The NVS stub counts commits and can fail one, so a save that skips or ignores the commit fails.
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
 * Contract: save encodes the 25-byte record and commits it; load decodes the same fields and CRC. The expected
 * bytes are the literal golden below, not the output of breath_filter_encode. Defect: a lossy or padded encoding,
 * a changed field order or schema version, a wrong checksum, a save without commit, or a load that drops the
 * generation, lifetime, or baseline. Why no stronger test: the real save and load run here over the NVS stub;
 * only physical flash behavior is beyond the host.
 */
static void test_filter_sync_roundtrip_25_bytes(void)
{
    breath_filter_record_t record = filter_record(7200u, 3600u, 3u); /**< One hour used. */
    breath_filter_record_t loaded;                                   /**< Loaded record. */
    uint8_t raw[64];                                                 /**< Stored bytes. */
    /*
     * Independent 25-byte record: version 1; generation 3; lifetime 7200 s; baseline 3600 s; then the
     * CRC-32/ISO-HDLC (poly 0xEDB88320, init and final XOR 0xFFFFFFFF) of the first 21 bytes. Derived outside
     * this project with Python 3 `zlib.crc32` over the 21 payload bytes 01 03 00000000 201c000000000000
     * 100e000000000000, which gives 0x4B5B0C7F. No project code produced any byte here.
     */
    static const uint8_t golden[25] = {
        0x01, 0x03, 0x00, 0x00, 0x00, 0x20, 0x1C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x10, 0x0E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x7F, 0x0C, 0x5B, 0x4B,
    };
    size_t n;                                                        /**< Stored length. */
    int i;                                                           /**< Namespace index. */

    /* A destination one byte shorter than the record is refused before any write. */
    memset(raw, 0x5A, sizeof(raw));
    CHECK(breath_filter_encode(&record, raw, 24) == 0);
    for (i = 0; i < 24; i++) {
        CHECK(raw[i] == 0x5A);
    }
    fake_nvs_reset();
    CHECK(breath_store_save_filter(&record) == ESP_OK);
    CHECK(fake_nvs_attempt_count == 1 && fake_nvs_write_count == 1 && fake_nvs_commit_count == 1);
    n = fake_nvs_read("filter", raw, sizeof(raw));
    CHECK(n == 25);
    CHECK(memcmp(raw, golden, 25) == 0);
    memset(&loaded, 0, sizeof(loaded));
    CHECK(breath_store_load_filter(&loaded) == ESP_OK);
    CHECK(loaded.version == 1u && loaded.generation == 3u);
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
    CHECK(tracker.record.version == 1u);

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
    breath_filter_tracker_account(&tracker, true, 1u);
    CHECK(tracker.record.lifetime_s == 1u && tracker.record.used_s == 0u && !tracker.dirty);
    CHECK(!breath_filter_checkpoint_due(&tracker, false, false, false, 100000u));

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
        breath_filter_tracker_account(&tracker, true, 1u);
    }
    CHECK(tracker.record.lifetime_s == 10u && tracker.dirty);
    /* The first attempt is due at 900 s; the write fails. */
    CHECK(breath_filter_checkpoint_due(&tracker, false, false, false, 900u));
    fake_nvs_fail_writes = 1;
    CHECK(breath_store_save_filter(&tracker.record) != ESP_OK);
    breath_filter_checkpoint_done(&tracker, false);
    CHECK(tracker.dirty && !tracker.persist_ok);
    CHECK(fake_nvs_write_count == 0 && fake_nvs_commit_count == 0 && fake_nvs_read("filter", (uint8_t[32]){0}, 32) == 0);
    /* A written record whose commit fails is a failed save; the record stays dirty. */
    fake_nvs_fail_commits = 1;
    CHECK(breath_store_save_filter(&tracker.record) != ESP_OK);
    CHECK(fake_nvs_commit_count == 0);
    breath_filter_checkpoint_done(&tracker, false);
    CHECK(tracker.dirty && !tracker.persist_ok);
    /* The next attempt waits another interval. */
    CHECK(!breath_filter_checkpoint_due(&tracker, false, false, false, 1799u));
    CHECK(breath_filter_checkpoint_due(&tracker, false, false, false, 1800u));
    CHECK(breath_store_save_filter(&tracker.record) == ESP_OK);
    CHECK(fake_nvs_commit_count == 1);
    breath_filter_checkpoint_done(&tracker, true);
    CHECK(!tracker.dirty && tracker.persist_ok);
}

/** State that the reset save callback observes: the live tracker and what it held while the save ran. */
typedef struct {
    const breath_filter_tracker_t *tracker; /**< Live owner filter state. */
    int calls;                              /**< Save calls. */
    uint64_t baseline_at_save;              /**< Live baseline while the save ran. */
    uint32_t generation_at_save;            /**< Live generation while the save ran. */
} reset_probe_t;

/** Saves through the real store and records the live tracker state at the moment of the save. */
static bool probe_save(const breath_filter_record_t *record, void *ctx)
{
    reset_probe_t *probe = ctx; /* Observation record. */

    probe->calls++;
    probe->baseline_at_save = probe->tracker->record.baseline_s;
    probe->generation_at_save = probe->tracker->record.generation;
    return breath_store_save_filter(record) == ESP_OK;
}

/**
 * Contract: breath_filter_reset, the sequence the owner runs for a filter reset, is admitted only when the blower and
 * the heater are off and the postrun finished; it saves the new record while the live tracker still holds the old
 * baseline, and installs the new baseline only after a committed save. A failed write or commit keeps the old
 * baseline, generation, and usage installed. Defect: a reset while running, a baseline installed before or without a
 * committed save, or a failed save reported as success. Why no stronger test: execute_filter_reset in breath_control.c
 * only forwards to this function and the real store; the owner task itself is not host-linkable.
 */
static void test_filter_reset_keeps_baseline_until_saved(void)
{
    breath_filter_record_t stored = filter_record(5000u, 1000u, 4u); /**< Pre-reset record. */
    breath_filter_record_t check;                                   /**< Decoded stored record. */
    breath_filter_tracker_t tracker;                                /**< Owner filter state. */
    reset_probe_t probe;                                            /**< Save observations. */
    uint8_t raw[64];                                                /**< Stored bytes. */

    fake_nvs_reset();
    CHECK(breath_store_save_filter(&stored) == ESP_OK);
    breath_filter_tracker_init(&tracker, BREATH_FILTER_LOAD_OK, &stored);
    CHECK(tracker.record.used_s == 4000u);
    memset(&probe, 0, sizeof(probe));
    probe.tracker = &tracker;

    /* A running blower, heater, or postrun refuses the reset before any save, and moves no clock. */
    CHECK(breath_filter_reset(&tracker, true, false, false, 2000u, probe_save, &probe) == BREATH_FILTER_RESET_BUSY);
    CHECK(breath_filter_reset(&tracker, false, true, false, 2000u, probe_save, &probe) == BREATH_FILTER_RESET_BUSY);
    CHECK(breath_filter_reset(&tracker, false, false, true, 2000u, probe_save, &probe) == BREATH_FILTER_RESET_BUSY);
    CHECK(probe.calls == 0 && tracker.last_attempt_s != 2000u);
    CHECK(tracker.record.baseline_s == 1000u && tracker.record.generation == 4u);

    /* A failed write refuses the reset and leaves the stored byte record at the old baseline. */
    fake_nvs_fail_writes = 1;
    CHECK(breath_filter_reset(&tracker, false, false, false, 2100u, probe_save, &probe) ==
          BREATH_FILTER_RESET_SAVE_FAILED);
    CHECK(probe.calls == 1 && !tracker.persist_ok && tracker.last_attempt_s == 2100u);
    CHECK(tracker.record.baseline_s == 1000u && tracker.record.lifetime_s == 5000u && tracker.record.used_s == 4000u);
    CHECK(tracker.record.generation == 4u);
    CHECK(fake_nvs_read("filter", raw, sizeof(raw)) == 25);
    CHECK(breath_filter_decode(raw, 25, &check) == BREATH_DECODE_OK);
    CHECK(check.baseline_s == 1000u && check.lifetime_s == 5000u && check.generation == 4u);

    /* A failed commit refuses the reset too: the stub stores the blob before the commit, so only the live state is
     * observable here, and it must keep the old baseline. */
    fake_nvs_fail_commits = 1;
    CHECK(breath_filter_reset(&tracker, false, false, false, 2101u, probe_save, &probe) ==
          BREATH_FILTER_RESET_SAVE_FAILED);
    CHECK(!tracker.persist_ok);
    CHECK(tracker.record.baseline_s == 1000u && tracker.record.used_s == 4000u && tracker.record.generation == 4u);

    /* A committed save: while it ran the old baseline was still installed, and only afterwards the new one. */
    CHECK(breath_filter_reset(&tracker, false, false, false, 2102u, probe_save, &probe) == BREATH_FILTER_RESET_OK);
    CHECK(probe.calls == 3 && probe.baseline_at_save == 1000u && probe.generation_at_save == 4u);
    CHECK(tracker.persist_ok && tracker.last_attempt_s == 2102u);
    CHECK(tracker.record.baseline_s == 5000u && tracker.record.used_s == 0u && tracker.record.generation == 5u);
    CHECK(fake_nvs_read("filter", raw, sizeof(raw)) == 25);
    CHECK(breath_filter_decode(raw, 25, &check) == BREATH_DECODE_OK);
    CHECK(check.baseline_s == 5000u && check.lifetime_s == 5000u && check.generation == 5u);
}

/**
 * Contract: a checkpoint happens only when usage is dirty, the blower and the heater are off, the postrun finished,
 * and 900 s passed since the last attempt; the enabled state is not an input, because the owner boots enabled in
 * Auto. Defect: a save while the blower or heater runs, during the postrun, or on every pass. Why no stronger test: the production rule decides the write and the real store executes it; the 20 ms owner
 * loop that calls it cannot run on the host.
 */
static void test_filter_checkpoint_only_outputs_idle(void)
{
    breath_filter_tracker_t tracker; /**< Owner filter state. */
    int i;                           /**< Blower second. */

    fake_nvs_reset();
    breath_filter_tracker_init(&tracker, BREATH_FILTER_LOAD_MISSING, NULL);
    for (i = 0; i < 5; i++) {
        breath_filter_tracker_account(&tracker, true, 1u);
    }
    CHECK(tracker.dirty && tracker.record.lifetime_s == 5u);
    CHECK(!breath_filter_checkpoint_due(&tracker, true, false, false, 900u));   /* blower on */
    CHECK(!breath_filter_checkpoint_due(&tracker, false, true, false, 900u));   /* heater on */
    CHECK(!breath_filter_checkpoint_due(&tracker, false, false, true, 900u));   /* postrun */
    CHECK(!breath_filter_checkpoint_due(&tracker, false, false, false, 899u));  /* gate */
    CHECK(breath_filter_checkpoint_due(&tracker, false, false, false, 900u));
    CHECK(breath_store_save_filter(&tracker.record) == ESP_OK);
    breath_filter_checkpoint_done(&tracker, true);
    CHECK(!tracker.dirty && tracker.persist_ok);
    CHECK(fake_nvs_write_count == 1);
    /* No further write until usage changes and the interval passes again. */
    CHECK(!breath_filter_checkpoint_due(&tracker, false, false, false, 1800u));
    breath_filter_tracker_account(&tracker, true, 1u);
    CHECK(!breath_filter_checkpoint_due(&tracker, false, false, false, 1799u));
    CHECK(breath_filter_checkpoint_due(&tracker, false, false, false, 1800u));
}

/*
 * Contract: the elapsed blower seconds are added in one account call, so a stalled owner pass that covers several
 * seconds keeps the usage total correct, and a pass with the blower off adds nothing. Defect: an account that adds
 * one second per call and loses the missed seconds, or one that counts time while the blower is off. Why no stronger
 * test: the checkpoint tests account one second at a time, which cannot show a lost multi-second interval.
 */
static void test_filter_account_seconds(void)
{
    breath_filter_tracker_t tracker; /* Owner filter state. */
    breath_filter_record_t record;   /* Loaded baseline. */

    memset(&record, 0, sizeof(record));
    record.version = BREATH_RECORD_VERSION;
    record.baseline_s = 100u;
    record.lifetime_s = 100u;
    record.used_s = 0u;
    fake_nvs_reset();
    breath_filter_tracker_init(&tracker, BREATH_FILTER_LOAD_OK, &record);
    CHECK(tracker.used_valid);

    breath_filter_tracker_account(&tracker, true, 3u);
    CHECK(tracker.record.lifetime_s == 103u);
    CHECK(tracker.record.used_s == 3u);
    CHECK(tracker.dirty);

    breath_filter_tracker_account(&tracker, false, 3u);
    CHECK(tracker.record.lifetime_s == 103u);

    breath_filter_tracker_account(&tracker, true, 0u);
    CHECK(tracker.record.lifetime_s == 103u);
}

int main(void)
{
    RUN(test_filter_sync_roundtrip_25_bytes);
    RUN(test_filter_missing_zero_corrupt_unknown);
    RUN(test_filter_failure_keeps_dirty);
    RUN(test_filter_reset_keeps_baseline_until_saved);
    RUN(test_filter_checkpoint_only_outputs_idle);
    RUN(test_filter_account_seconds);
    REPORT();
}
