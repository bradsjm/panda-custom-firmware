/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for the operating-state record of products/breath/main/breath_persist.c and its NVS adapter in
 * products/breath/main/breath_store.c, over the in-memory NVS stub.
 *
 * Contract under test: a restart keeps the last operating state. The record is namespace "breath", key "state",
 * 15 bytes: version 1, selected mode, flags (bit 0 on, bit 1 drying), drying seconds left, drying duration, and a
 * CRC-32. The decoder accepts only states the owner can reach. breath_state_save_due saves a change of the mode, the
 * on or off state, the drying flag, or the drying duration at once, saves a running drying timer again after 600 s,
 * and saves nothing while an update runs.
 *
 * Defect it detects: a layout or checksum defect, a save without a commit, a load that turns a damaged record into a
 * valid one, a decoder that accepts a mode of Off, a drying timer outside Dry, or time left beyond the duration, a
 * rule that never saves an Off, saves on every pass, saves the drying time early or never, or saves the update stop
 * (the unit would then stay Off after every firmware update).
 *
 * Why no stronger test covers it: no other suite reads this record. The owner side (the record of an owner state and
 * the restore at boot) runs in test/host/breath_owner. Real flash timing and power loss remain device checks.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_persist.h"
#include "breath_store.h"
#include "nvs.h"

#include "test.h"

/**
 * Contract: save writes the 15-byte record under "state" with a commit, and load returns the same fields. The bytes
 * are the literal golden below. Derived outside this project with Python 3 `zlib.crc32` over the 11 payload bytes
 * 01 02 03 b09a0000 c0a80000 (version 1, Dry, on and drying, 39600 s left, 43200 s total), which gives 0xAB199FDF.
 * Defect: a padded or reordered layout, a wrong checksum, a save without commit, or a missing key reported as a
 * readable record. Why no stronger test: this drives the production adapter over the stub.
 */
static void test_state_store_golden(void)
{
    static const uint8_t golden[15] = {
        0x01, 0x02, 0x03, 0xB0, 0x9A, 0x00, 0x00, 0xC0, 0xA8, 0x00, 0x00, 0xDF, 0x9F, 0x19, 0xAB,
    };
    breath_state_record_t record = {
        .selected = BREATH_MODE_DRY, .enabled = true, .dry_running = true, .dry_left_s = 39600u, .dry_total_s = 43200u,
    };
    breath_state_record_t loaded; /* Loaded record. */
    uint8_t raw[32];              /* Stored bytes. */
    size_t n;                     /* Stored length. */

    fake_nvs_reset();
    memset(&loaded, 0, sizeof(loaded));
    CHECK(breath_store_load_state(&loaded) == ESP_ERR_NVS_NOT_FOUND);
    CHECK(breath_store_save_state(&record) == ESP_OK);
    CHECK(fake_nvs_write_count == 1 && fake_nvs_commit_count == 1);
    n = fake_nvs_read("state", raw, sizeof(raw));
    CHECK(n == 15u);
    CHECK(memcmp(raw, golden, sizeof(golden)) == 0);
    CHECK(breath_store_load_state(&loaded) == ESP_OK);
    CHECK(loaded.selected == BREATH_MODE_DRY && loaded.enabled && loaded.dry_running);
    CHECK(loaded.dry_left_s == 39600u && loaded.dry_total_s == 43200u);

    /* A failed commit is a failed save. */
    fake_nvs_fail_commits = 1;
    CHECK(breath_store_save_state(&record) != ESP_OK);
}

/**
 * Contract: the decoder rejects a damaged byte and every state the owner cannot reach, and accepts an Off record
 * with a saved mode. Defect: a damaged record restored as a heating mode, or an Off unit restored as on. Why no
 * stronger test: the decoder is the only gate between flash and the owner at boot.
 */
static void test_state_decode_rejects(void)
{
    /* Literal Off record: version 1, On selected, no flags, no timer, CRC-32 0x45CB0512 (Python 3 zlib.crc32). */
    static const uint8_t off_on[15] = {
        0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x12, 0x05, 0xCB, 0x45,
    };
    breath_state_record_t r;     /* Decode target. */
    breath_state_record_t bad;   /* Record that the owner cannot reach. */
    uint8_t buf[32];             /* Encoded record. */
    uint8_t m[15];               /* Damaged copy. */
    size_t i;                    /* Byte index. */

    CHECK(breath_state_decode(off_on, sizeof(off_on), &r) == BREATH_DECODE_OK);
    CHECK(r.selected == BREATH_MODE_ON && !r.enabled && !r.dry_running);
    CHECK(breath_state_decode(off_on, 14u, &r) == BREATH_DECODE_BAD_LENGTH);
    for (i = 0; i < sizeof(off_on); i++) {
        memcpy(m, off_on, sizeof(m));
        m[i] ^= 0x01u;
        CHECK(breath_state_decode(m, sizeof(m), &r) != BREATH_DECODE_OK);
    }

    /* Each record below has a valid checksum, so only the value check can refuse it. */
    memset(&bad, 0, sizeof(bad));
    bad.selected = BREATH_MODE_OFF;
    bad.enabled = true;
    CHECK(breath_state_encode(&bad, buf, sizeof(buf)) == 15u);
    CHECK(breath_state_decode(buf, 15u, &r) == BREATH_DECODE_BAD_VALUE);

    bad = (breath_state_record_t){.selected = BREATH_MODE_ON, .enabled = true, .dry_running = true,
                                  .dry_left_s = 10u, .dry_total_s = 20u};
    CHECK(breath_state_encode(&bad, buf, sizeof(buf)) == 15u);
    CHECK(breath_state_decode(buf, 15u, &r) == BREATH_DECODE_BAD_VALUE);

    bad = (breath_state_record_t){.selected = BREATH_MODE_DRY, .enabled = false, .dry_running = true,
                                  .dry_left_s = 10u, .dry_total_s = 20u};
    CHECK(breath_state_encode(&bad, buf, sizeof(buf)) == 15u);
    CHECK(breath_state_decode(buf, 15u, &r) == BREATH_DECODE_BAD_VALUE);

    bad = (breath_state_record_t){.selected = BREATH_MODE_DRY, .enabled = true, .dry_running = true,
                                  .dry_left_s = 21u, .dry_total_s = 20u};
    CHECK(breath_state_encode(&bad, buf, sizeof(buf)) == 15u);
    CHECK(breath_state_decode(buf, 15u, &r) == BREATH_DECODE_BAD_VALUE);

    bad = (breath_state_record_t){.selected = BREATH_MODE_DRY, .enabled = true, .dry_running = true,
                                  .dry_left_s = 0u, .dry_total_s = 20u};
    CHECK(breath_state_encode(&bad, buf, sizeof(buf)) == 15u);
    CHECK(breath_state_decode(buf, 15u, &r) == BREATH_DECODE_BAD_VALUE);

    /* 99 h is the longest drying run; one second more is refused, the limit itself is accepted. */
    bad = (breath_state_record_t){.selected = BREATH_MODE_DRY, .enabled = true, .dry_running = true,
                                  .dry_left_s = 1u, .dry_total_s = 356401u};
    CHECK(breath_state_encode(&bad, buf, sizeof(buf)) == 15u);
    CHECK(breath_state_decode(buf, 15u, &r) == BREATH_DECODE_BAD_VALUE);
    bad.dry_total_s = 356400u;
    CHECK(breath_state_encode(&bad, buf, sizeof(buf)) == 15u);
    CHECK(breath_state_decode(buf, 15u, &r) == BREATH_DECODE_OK);

    /* A stopped timer with leftover seconds is not a reachable state. */
    bad = (breath_state_record_t){.selected = BREATH_MODE_DRY, .enabled = true, .dry_left_s = 5u};
    CHECK(breath_state_encode(&bad, buf, sizeof(buf)) == 15u);
    CHECK(breath_state_decode(buf, 15u, &r) == BREATH_DECODE_BAD_VALUE);
}

/**
 * Contract: a change is due at once, an unchanged state is not, a running timer is due again at 600 s and not at
 * 599 s, and nothing is due during an update. Defect: an Off that is never saved, a save on every pass, a timer that
 * is saved early or never, or the update stop saved as Off. Why no stronger test: this is the only save rule.
 */
static void test_state_save_due(void)
{
    breath_state_record_t saved = {.selected = BREATH_MODE_AUTO, .enabled = true};
    breath_state_record_t cur = saved;
    breath_state_record_t dry = {.selected = BREATH_MODE_DRY, .enabled = true, .dry_running = true,
                                 .dry_left_s = 3000u, .dry_total_s = 43200u};
    breath_state_record_t dry_later = dry;

    CHECK(!breath_state_save_due(&saved, &cur, false, 100u, 0u));
    cur.enabled = false;
    CHECK(breath_state_save_due(&saved, &cur, false, 100u, 99u));
    CHECK(!breath_state_save_due(&saved, &cur, true, 100u, 0u));
    cur = saved;
    cur.selected = BREATH_MODE_ON;
    CHECK(breath_state_save_due(&saved, &cur, false, 100u, 99u));

    dry_later.dry_left_s = 2500u;
    CHECK(!breath_state_save_due(&dry, &dry_later, false, 1599u, 1000u));
    CHECK(breath_state_save_due(&dry, &dry_later, false, 1600u, 1000u));
    CHECK(!breath_state_save_due(&dry, &dry_later, true, 1600u, 1000u));
    /* A new drying run with another duration is due at once. */
    dry_later.dry_total_s = 3600u;
    CHECK(breath_state_save_due(&dry, &dry_later, false, 1001u, 1000u));
    /* Unsigned elapsed time across a 64-bit wrap still reaches the interval. */
    dry_later = dry;
    CHECK(breath_state_save_due(&dry, &dry_later, false, 599u, UINT64_MAX));
}

int main(void)
{
    RUN(test_state_store_golden);
    RUN(test_state_decode_rejects);
    RUN(test_state_save_due);
    REPORT();
}
