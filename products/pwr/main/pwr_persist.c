/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure persistence logic. See pwr_persist.h.
 * Owner: PWR logic (pure part).
 */
#include <string.h>

#include "pwr_meter_logic.h"
#include "pwr_persist.h"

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

/** CRC-16/CCITT-FALSE of n bytes. */
static uint16_t crc16(const uint8_t *p, size_t n)
{
    uint16_t crc = 0xFFFF; /* Running CRC. */
    size_t i;              /* Byte index. */
    int b;                 /* Bit index. */

    for (i = 0; i < n; i++) {
        crc ^= (uint16_t)((uint16_t)p[i] << 8);
        for (b = 0; b < 8; b++) {
            crc = (uint16_t)((crc & 0x8000u) != 0 ? ((unsigned)crc << 1) ^ 0x1021u : (unsigned)crc << 1);
        }
    }
    return crc;
}

/** Serializes a lockout record. */
void pwr_trip_encode(const pwr_trip_record_t *rec, uint8_t out[PWR_TRIP_BLOB_LEN])
{
    uint16_t crc; /* CRC of the first 16 bytes. */

    out[0] = PWR_TRIP_BLOB_MAGIC;
    out[1] = PWR_TRIP_BLOB_VERSION;
    put_u32(out + 2, rec->generation);
    out[6] = (uint8_t)rec->check;
    out[7] = (uint8_t)rec->unit;
    put_u32(out + 8, (uint32_t)rec->value_milli);
    put_u32(out + 12, rec->uptime_s);
    crc = crc16(out, 16);
    out[16] = (uint8_t)crc;
    out[17] = (uint8_t)(crc >> 8);
}

/** Decodes a stored lockout blob. */
pwr_rec_state_t pwr_trip_decode(const uint8_t *blob, size_t len, pwr_trip_record_t *rec)
{
    uint16_t crc; /* Stored CRC. */

    if (blob == NULL) {
        return PWR_REC_MISSING;
    }
    if (len != PWR_TRIP_BLOB_LEN || blob[0] != PWR_TRIP_BLOB_MAGIC || blob[1] != PWR_TRIP_BLOB_VERSION) {
        return PWR_REC_ERROR;
    }
    crc = (uint16_t)(blob[16] | ((uint16_t)blob[17] << 8));
    if (crc != crc16(blob, 16) || blob[6] < PWR_CHECK_P1 || blob[6] > PWR_CHECK_P8 || blob[7] > PWR_UNIT_S ||
        get_u32(blob + 2) == 0) {
        return PWR_REC_ERROR;
    }
    rec->generation = get_u32(blob + 2);
    rec->check = (pwr_check_t)blob[6];
    rec->unit = (pwr_unit_t)blob[7];
    rec->value_milli = (int32_t)get_u32(blob + 8);
    rec->uptime_s = get_u32(blob + 12);
    return PWR_REC_OK;
}

/** Decodes the stored relay_last byte. */
pwr_rec_state_t pwr_relay_last_decode(const uint8_t *value, bool *on)
{
    if (value == NULL) {
        return PWR_REC_MISSING;
    }
    if (*value > 1) {
        return PWR_REC_ERROR;
    }
    *on = *value == 1;
    return PWR_REC_OK;
}

/** Initializes persistence state from the boot records. */
void pwr_persist_init(pwr_persist_state_t *s, const pwr_boot_records_t *r, int64_t now_us)
{
    memset(s, 0, sizeof(*s));
    s->trip_persist_ok = true;
    s->energy_valid = r->energy_state != PWR_REC_ERROR;
    s->energy_reported_mwh = r->energy_state == PWR_REC_OK ? r->energy_mwh : 0;
    s->energy_ram_mwh = s->energy_reported_mwh;
    s->energy_last_ok_us = now_us;
    s->energy_last_attempt_us = now_us;
    if (r->trip_state == PWR_REC_OK) {
        s->trip_gen = r->trip.generation;
    }
}

/** Records a relay change. */
void pwr_persist_relay_changed(pwr_persist_state_t *s, bool on, int64_t now_us)
{
    s->relay_gen++;
    s->relay_dirty = true;
    s->relay_value = on;
    s->relay_fail = false;
    s->relay_due_us = on ? now_us + PWR_PERSIST_ON_DELAY_US : now_us;
}

/** Records the latest RAM energy total. */
void pwr_persist_energy_update(pwr_persist_state_t *s, uint64_t ram_mwh)
{
    s->energy_ram_mwh = ram_mwh;
}

/** Starts a trip write. */
void pwr_persist_trip_set(pwr_persist_state_t *s, const pwr_trip_record_t *rec, int64_t now_us)
{
    if (rec->generation < s->trip_gen) {
        return; /* An older generation never replaces a newer one. */
    }
    s->trip_kind = PWR_WRITE_TRIP_SET;
    s->trip_rec = *rec;
    s->trip_gen = rec->generation;
    s->trip_due_us = now_us;
    s->trip_persist_ok = true;
}

/** Starts a lockout delete. */
void pwr_persist_trip_clear(pwr_persist_state_t *s, uint32_t generation, int64_t now_us)
{
    if (generation < s->trip_gen) {
        return; /* The delete belongs to an older generation than a newer trip. */
    }
    s->trip_kind = PWR_WRITE_TRIP_CLEAR;
    s->trip_gen = generation;
    s->trip_due_us = now_us;
    s->trip_persist_ok = true;
}

/** Marks the start of an OTA gate. */
void pwr_persist_ota_begin(pwr_persist_state_t *s, bool relay_on, int64_t now_us)
{
    s->ota_relay_done = false;
    s->ota_energy_done = false;
    pwr_persist_relay_changed(s, relay_on, now_us);
    s->relay_due_us = now_us; /* The checkpoint write is not delayed even when it records on. */
}

/** Returns true when the energy checkpoint rules allow a write now. */
static bool energy_due(const pwr_persist_state_t *s, int64_t now_us)
{
    uint64_t delta;     /* Unreported energy. */
    int64_t since_ok;   /* Time since the last successful write. */

    if (!s->energy_valid || s->energy_ram_mwh <= s->energy_reported_mwh) {
        return false;
    }
    if (s->energy_attempted && now_us - s->energy_last_attempt_us < PWR_ENERGY_MIN_INTERVAL_US) {
        return false; /* At most one flash attempt per minute, also after a failure. */
    }
    delta = s->energy_ram_mwh - s->energy_reported_mwh;
    since_ok = now_us - s->energy_last_ok_us;
    return (since_ok >= PWR_ENERGY_MIN_INTERVAL_US && delta >= PWR_ENERGY_DELTA_MWH) ||
           since_ok >= PWR_ENERGY_MAX_INTERVAL_US;
}

/** Returns the next due write. */
pwr_write_plan_t pwr_persist_due(const pwr_persist_state_t *s, int64_t now_us, bool ota)
{
    pwr_write_plan_t plan; /* Result. */
    int i;                 /* Named-key index. */

    memset(&plan, 0, sizeof(plan));
    if (s->trip_kind != PWR_WRITE_NONE && now_us >= s->trip_due_us) {
        plan.kind = s->trip_kind;
        plan.generation = s->trip_gen;
        plan.trip_generation = s->trip_gen;
        plan.trip = s->trip_rec;
        return plan;
    }
    if (s->energy_reset_pending && now_us >= s->energy_reset_due_us) {
        plan.kind = PWR_WRITE_ENERGY_RESET; /* The one energy writer: armed resets run here. */
        plan.generation = s->energy_gen;
        plan.energy_mwh = 0;
        return plan;
    }
    if (s->relay_dirty && now_us >= s->relay_due_us) {
        plan.kind = PWR_WRITE_RELAY_LAST;
        plan.generation = s->relay_gen;
        plan.relay_on = s->relay_value;
        plan.ota = ota && !s->ota_relay_done;
        return plan;
    }
    if (ota && !s->ota_energy_done && s->energy_valid && s->energy_ram_mwh > s->energy_reported_mwh) {
        plan.kind = PWR_WRITE_ENERGY;
        plan.generation = s->energy_gen;
        plan.energy_mwh = s->energy_ram_mwh;
        plan.ota = true;
        return plan;
    }
    if (energy_due(s, now_us)) {
        plan.kind = PWR_WRITE_ENERGY;
        plan.generation = s->energy_gen;
        plan.energy_mwh = s->energy_ram_mwh;
        return plan;
    }
    for (i = 0; i < PWR_SLOT_COUNT; i++) {
        if (s->slot[i].pending && now_us >= s->slot[i].due_us) {
            plan.kind = s->slot[i].erase ? PWR_WRITE_SLOT_ERASE : PWR_WRITE_SLOT;
            plan.slot = (pwr_slot_t)i;
            plan.generation = s->slot[i].gen;
            return plan;
        }
    }
    return plan;
}

/** Returns the plan of an explicit energy reset. */
pwr_write_plan_t pwr_persist_energy_reset_plan(const pwr_persist_state_t *s)
{
    pwr_write_plan_t plan; /* Result. */

    memset(&plan, 0, sizeof(plan));
    plan.kind = PWR_WRITE_ENERGY_RESET;
    plan.generation = s->energy_gen;
    plan.energy_mwh = 0;
    return plan;
}

/** Arms an explicit energy zero write. */
void pwr_persist_energy_reset(pwr_persist_state_t *s, int64_t now_us)
{
    s->energy_reset_pending = true;
    s->energy_reset_due_us = now_us;
}

/** True while an armed zero write has not retired. */
bool pwr_persist_energy_reset_pending(const pwr_persist_state_t *s)
{
    return s->energy_reset_pending;
}

void pwr_persist_slot_request(pwr_persist_state_t *s, pwr_slot_t slot, bool erase, int64_t now_us)
{
    pwr_slot_state_t *sl; /* Named key to update. */

    if ((unsigned)slot >= (unsigned)PWR_SLOT_COUNT) {
        return;
    }
    sl = &s->slot[slot];
    sl->pending = true;
    sl->erase = erase;
    sl->gen++;
    if (!sl->fail) {
        sl->due_us = now_us; /* A failed key keeps its retry time so a retry storm cannot start. */
    }
}

void pwr_persist_slot_cancel(pwr_persist_state_t *s, pwr_slot_t slot)
{
    if ((unsigned)slot >= (unsigned)PWR_SLOT_COUNT) {
        return;
    }
    s->slot[slot].pending = false;
    s->slot[slot].fail = false;
}

bool pwr_persist_slot_ok(const pwr_persist_state_t *s, pwr_slot_t slot)
{
    return (unsigned)slot < (unsigned)PWR_SLOT_COUNT && !s->slot[slot].fail;
}

/** Reports the outcome of a plan. */
void pwr_persist_complete(pwr_persist_state_t *s, const pwr_write_plan_t *plan, bool success, int64_t now_us)
{
    switch (plan->kind) {
    case PWR_WRITE_TRIP_SET:
    case PWR_WRITE_TRIP_CLEAR:
        if (plan->kind != s->trip_kind || plan->trip_generation != s->trip_gen) {
            return; /* Stale completion. */
        }
        if (success) {
            s->trip_kind = PWR_WRITE_NONE;
            s->trip_persist_ok = true;
        } else {
            s->trip_persist_ok = false;
            s->trip_due_us = now_us + PWR_PERSIST_RETRY_US;
        }
        break;
    case PWR_WRITE_RELAY_LAST:
        if (plan->ota) {
            s->ota_relay_done = true;
        }
        if (plan->generation != s->relay_gen) {
            return; /* A newer relay change replaced this plan. */
        }
        if (success) {
            s->relay_dirty = false;
            s->relay_fail = false;
        } else {
            s->relay_fail = true;
            s->relay_due_us = now_us + PWR_PERSIST_RETRY_US;
        }
        break;
    case PWR_WRITE_ENERGY:
        if (plan->ota) {
            s->ota_energy_done = true;
        }
        if (plan->generation != s->energy_gen) {
            return; /* A reset replaced the baseline. */
        }
        s->energy_last_attempt_us = now_us;
        s->energy_attempted = true;
        if (success) {
            s->energy_reported_mwh = plan->energy_mwh;
            s->energy_last_ok_us = now_us;
        }
        break;
    case PWR_WRITE_ENERGY_RESET:
        if (plan->generation != s->energy_gen) {
            return;
        }
        s->energy_last_attempt_us = now_us;
        s->energy_attempted = true;
        if (success) {
            s->energy_reset_pending = false;
            s->energy_reported_mwh = 0;
            s->energy_ram_mwh = 0;
            s->energy_valid = true;
            s->energy_last_ok_us = now_us;
            s->energy_gen++;
        } else {
            s->energy_reset_due_us = now_us + PWR_PERSIST_RETRY_US; /* The flush loop retries. */
        }
        break;
    case PWR_WRITE_SLOT:
    case PWR_WRITE_SLOT_ERASE: {
        pwr_slot_state_t *sl = &s->slot[plan->slot]; /* Named key of the plan. */

        if (success) {
            if (plan->generation == sl->gen) {
                sl->pending = false;
                sl->fail = false;
            } else {
                sl->fail = false;
                sl->due_us = now_us; /* A newer request waits for the next pass. */
            }
        } else {
            sl->fail = true;
            sl->due_us = now_us + PWR_PERSIST_RETRY_US;
        }
        break;
    }
    case PWR_WRITE_NONE:
    default:
        break;
    }
}

/** Reports the outcome of an energy reset and clears the accumulator on success. */
void pwr_persist_complete_energy_reset(pwr_persist_state_t *s, pwr_energy_t *e, bool ram_cleared, bool success,
                                       int64_t now_us)
{
    pwr_write_plan_t plan = pwr_persist_energy_reset_plan(s); /* The reset plan. */

    pwr_persist_complete(s, &plan, success, now_us);
    if (success && !ram_cleared) {
        pwr_energy_reset(e);
    } else if (success) {
        s->energy_ram_mwh = e->total_mwh; /* RAM kept counting after the Touch reset: that total stays reported. */
    }
}

/** False while an off write of relay_last is failing. */
bool pwr_persist_relay_ok(const pwr_persist_state_t *s)
{
    return !(s->relay_dirty && s->relay_fail && !s->relay_value);
}

/** False while a lockout write or delete is failing. */
bool pwr_persist_trip_ok(const pwr_persist_state_t *s)
{
    return s->trip_persist_ok;
}

/** Returns the committed energy total. */
bool pwr_persist_energy_reported(const pwr_persist_state_t *s, uint64_t *mwh)
{
    *mwh = s->energy_reported_mwh;
    return s->energy_valid;
}
