/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure record codecs, filter accounting rules, and the operating-state save rule of the Breath heater. The filter and
 * operating-state records have an explicit little-endian layout with a schema version and a CRC-32, never a padded C
 * struct. The fault list is RAM only and is not encoded here. The checkpoint, reset, and save rules decide when the
 * owner may write; the synchronous adapter in breath_store.c performs the NVS call.
 * Owner: Breath product, Slice D. Contract: system contract 7.2 and 10.2.
 */
#include <string.h>

#include "breath_persist.h"

/** Bytes of the filter record: version, generation, lifetime, baseline, checksum. */
#define FILTER_LEN 25
/** Bytes of the operating-state record: version, mode, flags, drying left, drying total, checksum. */
#define STATE_LEN 15
/** Flag bit of the operating-state record: the unit is on. */
#define STATE_FLAG_ENABLED 0x01u
/** Flag bit of the operating-state record: the drying timer runs. */
#define STATE_FLAG_DRY 0x02u
/** Bytes of the checksum that ends the record. */
#define CRC_LEN 4

/** Writes a 32-bit value little endian. */
static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

/** Reads a 32-bit little-endian value. */
static uint32_t get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/** Writes a 64-bit value little endian. */
static void put_u64(uint8_t *p, uint64_t v)
{
    uint8_t i; /**< Byte index. */

    for (i = 0; i < 8; i++) {
        p[i] = (uint8_t)(v >> (8u * i));
    }
}

/** Reads a 64-bit little-endian value. */
static uint64_t get_u64(const uint8_t *p)
{
    uint64_t v = 0; /**< Value under construction. */
    uint8_t i;      /**< Byte index. */

    for (i = 0; i < 8; i++) {
        v |= (uint64_t)p[i] << (8u * i);
    }
    return v;
}

/** CRC-32/ISO-HDLC of n bytes. Detects every single-byte change and every version or length mismatch it guards. */
static uint32_t crc32_bytes(const uint8_t *p, size_t n)
{
    uint32_t crc = 0xFFFFFFFFu; /**< Running CRC. */
    size_t i;                   /**< Byte index. */
    int b;                      /**< Bit index. */

    for (i = 0; i < n; i++) {
        crc ^= p[i];
        for (b = 0; b < 8; b++) {
            crc = (crc & 1u) != 0 ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

/** Writes the CRC of the first payload_len bytes into the last four bytes of buf. */
static void put_crc(uint8_t *buf, size_t payload_len)
{
    put_u32(buf + payload_len, crc32_bytes(buf, payload_len));
}

/** Returns the used seconds of a record, clamped at zero. */
static uint64_t used_seconds(const breath_filter_record_t *record)
{
    return record->lifetime_s >= record->baseline_s ? record->lifetime_s - record->baseline_s : 0;
}

size_t breath_filter_encode(const breath_filter_record_t *record, uint8_t *buf, size_t cap)
{
    if (record == NULL || buf == NULL || cap < FILTER_LEN) {
        return 0;
    }
    buf[0] = BREATH_RECORD_VERSION;
    put_u32(buf + 1, record->generation);
    put_u64(buf + 5, record->lifetime_s);
    put_u64(buf + 13, record->baseline_s);
    put_crc(buf, FILTER_LEN - CRC_LEN);
    return FILTER_LEN;
}

breath_decode_t breath_filter_decode(const uint8_t *buf, size_t len, breath_filter_record_t *record)
{
    breath_filter_record_t out; /**< Record under construction. */

    if (buf == NULL || record == NULL) {
        return BREATH_DECODE_ABSENT;
    }
    if (len == 0) {
        return BREATH_DECODE_ABSENT;
    }
    if (len != FILTER_LEN) {
        return BREATH_DECODE_BAD_LENGTH;
    }
    if (buf[0] != BREATH_RECORD_VERSION) {
        return BREATH_DECODE_BAD_VERSION;
    }
    if (get_u32(buf + FILTER_LEN - CRC_LEN) != crc32_bytes(buf, FILTER_LEN - CRC_LEN)) {
        return BREATH_DECODE_BAD_CHECKSUM;
    }
    memset(&out, 0, sizeof(out));
    out.version = buf[0];
    out.generation = get_u32(buf + 1);
    out.lifetime_s = get_u64(buf + 5);
    out.baseline_s = get_u64(buf + 13);
    out.used_s = used_seconds(&out);
    *record = out;
    return BREATH_DECODE_OK;
}

size_t breath_state_encode(const breath_state_record_t *record, uint8_t *buf, size_t cap)
{
    if (record == NULL || buf == NULL || cap < STATE_LEN) {
        return 0;
    }
    buf[0] = BREATH_STATE_RECORD_VERSION;
    buf[1] = (uint8_t)record->selected;
    buf[2] = (uint8_t)((record->enabled ? STATE_FLAG_ENABLED : 0u) | (record->dry_running ? STATE_FLAG_DRY : 0u));
    put_u32(buf + 3, record->dry_left_s);
    put_u32(buf + 7, record->dry_total_s);
    put_crc(buf, STATE_LEN - CRC_LEN);
    return STATE_LEN;
}

breath_decode_t breath_state_decode(const uint8_t *buf, size_t len, breath_state_record_t *record)
{
    breath_state_record_t out; /**< Record under construction. */
    uint8_t flags;             /**< Flag byte. */

    if (buf == NULL || record == NULL || len == 0) {
        return BREATH_DECODE_ABSENT;
    }
    if (len != STATE_LEN) {
        return BREATH_DECODE_BAD_LENGTH;
    }
    if (buf[0] != BREATH_STATE_RECORD_VERSION) {
        return BREATH_DECODE_BAD_VERSION;
    }
    if (get_u32(buf + STATE_LEN - CRC_LEN) != crc32_bytes(buf, STATE_LEN - CRC_LEN)) {
        return BREATH_DECODE_BAD_CHECKSUM;
    }
    flags = buf[2];
    if (buf[1] != BREATH_MODE_AUTO && buf[1] != BREATH_MODE_ON && buf[1] != BREATH_MODE_DRY) {
        return BREATH_DECODE_BAD_VALUE;
    }
    if ((flags & (uint8_t)~(STATE_FLAG_ENABLED | STATE_FLAG_DRY)) != 0u) {
        return BREATH_DECODE_BAD_VALUE;
    }
    memset(&out, 0, sizeof(out));
    out.selected = (breath_mode_t)buf[1];
    out.enabled = (flags & STATE_FLAG_ENABLED) != 0u;
    out.dry_running = (flags & STATE_FLAG_DRY) != 0u;
    out.dry_left_s = get_u32(buf + 3);
    out.dry_total_s = get_u32(buf + 7);
    if (out.dry_running) {
        /* A running timer exists only in Dry with the unit on, and its time left fits in its duration. */
        if (out.selected != BREATH_MODE_DRY || !out.enabled || out.dry_left_s == 0u ||
            out.dry_left_s > out.dry_total_s || out.dry_total_s > (uint32_t)BREATH_DRY_CUSTOM_MAX_H * 3600u) {
            return BREATH_DECODE_BAD_VALUE;
        }
    } else if (out.dry_left_s != 0u || out.dry_total_s != 0u) {
        return BREATH_DECODE_BAD_VALUE;
    }
    *record = out;
    return BREATH_DECODE_OK;
}

bool breath_state_save_due(const breath_state_record_t *saved, const breath_state_record_t *current, bool ota_active,
                           uint64_t now_s, uint64_t last_attempt_s)
{
    if (saved == NULL || current == NULL || ota_active) {
        return false;
    }
    if (saved->selected != current->selected || saved->enabled != current->enabled ||
        saved->dry_running != current->dry_running || saved->dry_total_s != current->dry_total_s) {
        return true;
    }
    /* Unsigned subtraction gives the elapsed seconds across a 64-bit wrap without overflow. */
    return current->dry_running && (uint64_t)(now_s - last_attempt_s) >= BREATH_STATE_DRY_SAVE_S;
}

bool breath_filter_commit_due(uint64_t now_s, uint64_t last_commit_s)
{
    /* Unsigned subtraction gives the elapsed seconds across a 64-bit wrap without overflow. */
    return (uint64_t)(now_s - last_commit_s) >= BREATH_FILTER_COMMIT_MIN_S;
}

void breath_filter_tracker_init(breath_filter_tracker_t *tracker, breath_filter_load_t status,
                                const breath_filter_record_t *record)
{
    if (tracker == NULL) {
        return;
    }
    memset(tracker, 0, sizeof(*tracker));
    tracker->record.version = BREATH_RECORD_VERSION;
    tracker->last_attempt_s = 0u;
    switch (status) {
    case BREATH_FILTER_LOAD_OK:
        if (record != NULL) {
            tracker->record = *record;
            tracker->record.version = BREATH_RECORD_VERSION;
            tracker->used_valid = true;
            tracker->persist_ok = true;
        }
        break;
    case BREATH_FILTER_LOAD_MISSING:
        tracker->used_valid = true;
        tracker->persist_ok = true;
        break;
    case BREATH_FILTER_LOAD_UNREADABLE:
    default:
        tracker->used_valid = false;
        tracker->persist_ok = false;
        break;
    }
}

void breath_filter_tracker_account(breath_filter_tracker_t *tracker, bool blower_on, uint32_t seconds)
{
    if (tracker == NULL || !blower_on || seconds == 0u) {
        return;
    }
    tracker->record.lifetime_s += seconds;
    if (tracker->used_valid) {
        tracker->record.used_s = used_seconds(&tracker->record);
        tracker->dirty = true;
    }
}

bool breath_filter_checkpoint_due(breath_filter_tracker_t *tracker, bool blower_on, bool heater_on,
                                  bool postrun_active, uint64_t now_s)
{
    if (tracker == NULL || !tracker->used_valid || !tracker->dirty) {
        return false;
    }
    if (blower_on || heater_on || postrun_active) {
        return false;
    }
    if (!breath_filter_commit_due(now_s, tracker->last_attempt_s)) {
        return false;
    }
    tracker->last_attempt_s = now_s;
    return true;
}

void breath_filter_checkpoint_done(breath_filter_tracker_t *tracker, bool ok)
{
    if (tracker == NULL) {
        return;
    }
    tracker->persist_ok = ok;
    if (ok) {
        tracker->dirty = false;
    }
}

bool breath_filter_reset_record(const breath_filter_tracker_t *tracker, bool blower_on, bool heater_on,
                                bool postrun_active, breath_filter_record_t *record)
{
    if (tracker == NULL || record == NULL || blower_on || heater_on || postrun_active) {
        return false;
    }
    *record = tracker->record;
    record->version = BREATH_RECORD_VERSION;
    record->baseline_s = record->lifetime_s;
    record->used_s = 0u;
    record->generation++;
    return true;
}

void breath_filter_reset_done(breath_filter_tracker_t *tracker, const breath_filter_record_t *record, bool ok,
                              uint64_t now_s)
{
    if (tracker == NULL) {
        return;
    }
    tracker->last_attempt_s = now_s;
    if (!ok || record == NULL) {
        tracker->persist_ok = false;
        return;
    }
    tracker->record = *record;
    tracker->record.version = BREATH_RECORD_VERSION;
    tracker->record.used_s = 0u;
    tracker->used_valid = true;
    tracker->persist_ok = true;
    tracker->dirty = false;
}

breath_filter_reset_result_t breath_filter_reset(breath_filter_tracker_t *tracker, bool blower_on, bool heater_on,
                                                 bool postrun_active, uint64_t now_s, breath_filter_save_fn save,
                                                 void *ctx)
{
    breath_filter_record_t record; /* New baseline record. */
    bool saved;                    /* True when the record is committed. */

    if (save == NULL || !breath_filter_reset_record(tracker, blower_on, heater_on, postrun_active, &record)) {
        return BREATH_FILTER_RESET_BUSY;
    }
    saved = save(&record, ctx);
    breath_filter_reset_done(tracker, &record, saved, now_s); /* The baseline moves only after a committed save. */
    return saved ? BREATH_FILTER_RESET_OK : BREATH_FILTER_RESET_SAVE_FAILED;
}
