/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure persistence logic: when to write relay_last, the lockout record, and the energy total, the explicit
 * record codecs, and the generation rules. It holds no NVS code. The adapter in the owner executes a
 * plan with nvs_set plus nvs_commit and reports the outcome. A nvs_set without nvs_commit is no persistence.
 * Owner: PWR logic (pure part). Contract: phase3-contract.md section 5 and products/pwr/API.md
 * (relay persistence and protection).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pwr_types.h"

/** Delay of a relay-on write and retry interval of every failed write, in microseconds. */
#define PWR_PERSIST_ON_DELAY_US 5000000
/** Retry interval of every failed write, in microseconds. */
#define PWR_PERSIST_RETRY_US 5000000
/** Energy checkpoint thresholds: 60 s and 10 Wh, or 30 min with any delta. */
#define PWR_ENERGY_MIN_INTERVAL_US 60000000
/** Energy delta in mWh that makes a checkpoint due after PWR_ENERGY_MIN_INTERVAL_US. */
#define PWR_ENERGY_DELTA_MWH 10000
/** Interval in microseconds after which any energy delta makes a checkpoint due. */
#define PWR_ENERGY_MAX_INTERVAL_US 1800000000

/** Size of the serialized lockout record in bytes. */
#define PWR_TRIP_BLOB_LEN 18
/** Magic byte of the lockout record. */
#define PWR_TRIP_BLOB_MAGIC 0x54
/** Version of the lockout record. */
#define PWR_TRIP_BLOB_VERSION 1

/** Serializes a record into out (PWR_TRIP_BLOB_LEN bytes): magic, version, generation, check, unit, value, uptime, CRC-16. */
void pwr_trip_encode(const pwr_trip_record_t *rec, uint8_t out[PWR_TRIP_BLOB_LEN]);
/**
 * Decodes a stored lockout blob. A NULL blob is a missing record. Any other length, magic, version, check,
 * unit, generation, or CRC fault is PWR_REC_ERROR, which boot treats as a lockout.
 */
pwr_rec_state_t pwr_trip_decode(const uint8_t *blob, size_t len, pwr_trip_record_t *rec);
/** Decodes the stored relay_last byte: 0 off, 1 on, anything else PWR_REC_ERROR. Sets *on when OK. */
pwr_rec_state_t pwr_relay_last_decode(const uint8_t *value, bool *on);

/** Initializes persistence state from the boot records at now_us. */
void pwr_persist_init(pwr_persist_state_t *s, const pwr_boot_records_t *records, int64_t now_us);
/**
 * Records a relay change. Off is due now. On is due PWR_PERSIST_ON_DELAY_US later, and a later change
 * replaces the pending value and its generation, so a stale plan can never complete the newer value.
 */
void pwr_persist_relay_changed(pwr_persist_state_t *s, bool on, int64_t now_us);
/** Records the latest RAM energy total. */
void pwr_persist_energy_update(pwr_persist_state_t *s, uint64_t ram_mwh);
/** Starts a trip write for rec at now_us. Replaces any pending trip write of an older generation. */
void pwr_persist_trip_set(pwr_persist_state_t *s, const pwr_trip_record_t *rec, int64_t now_us);
/** Starts a lockout delete for generation at now_us. A write of a newer generation is not replaced. */
void pwr_persist_trip_clear(pwr_persist_state_t *s, uint32_t generation, int64_t now_us);
/** Marks the start of an OTA gate: queues a relay_last write of the current relay state and arms the one-time energy checkpoint. */
void pwr_persist_ota_begin(pwr_persist_state_t *s, bool relay_on, int64_t now_us);
/**
 * Returns the next due write at now_us, or kind PWR_WRITE_NONE. Order: lockout record, armed energy reset,
 * relay_last, energy checkpoint.
 * With ota true the energy checkpoint is due once, ignoring its interval and threshold. The relay checkpoint
 * is the write that pwr_persist_ota_begin queued.
 */
pwr_write_plan_t pwr_persist_due(const pwr_persist_state_t *s, int64_t now_us, bool ota);
/**
 * Arms an explicit energy zero write (E5): the scheduler emits it from pwr_persist_due and the owner executes
 * it in its flush loop, so the energy key has one writer. Due at once, replacing any pending arm.
 */
void pwr_persist_energy_reset(pwr_persist_state_t *s, int64_t now_us);
/** True while an armed zero write has not retired. */
bool pwr_persist_energy_reset_pending(const pwr_persist_state_t *s);
/**
 * Requests one named-key write or erase. A request replaces the pending operation of the same key and increments its
 * generation; it is due now, unless an earlier attempt of that key failed, in which case the retry time stays. An OTA
 * gate never delays a named key.
 */
void pwr_persist_slot_request(pwr_persist_state_t *s, pwr_slot_t slot, bool erase, int64_t now_us);
/** Cancels a pending named-key operation. A write already in flight still completes and is ignored. */
void pwr_persist_slot_cancel(pwr_persist_state_t *s, pwr_slot_t slot);
/** True while the named key has no failed attempt: the last attempt succeeded, or none ran. */
bool pwr_persist_slot_ok(const pwr_persist_state_t *s, pwr_slot_t slot);
/** Returns the plan of an explicit energy reset (value zero). It does not depend on the due state. */
pwr_write_plan_t pwr_persist_energy_reset_plan(const pwr_persist_state_t *s);
/**
 * Reports the outcome of a plan. A plan whose generation is no longer current changes nothing, so a late
 * completion can neither clear nor resurrect newer state. A failed write retries after
 * PWR_PERSIST_RETRY_US with the same generation.
 */
void pwr_persist_complete(pwr_persist_state_t *s, const pwr_write_plan_t *plan, bool success, int64_t now_us);
/**
 * Reports the outcome of an energy reset. On success sets the reported total to zero, marks the record valid,
 * and clears the counter baseline and remainder in e in the same step, unless ram_cleared: a stock Touch reset already
 * cleared RAM when it applied, so the energy counted since then is kept. On failure nothing changes.
 */
void pwr_persist_complete_energy_reset(pwr_persist_state_t *s, pwr_energy_t *e, bool ram_cleared, bool success,
                                       int64_t now_us);
/** False while an off write of relay_last is failing (G18). */
bool pwr_persist_relay_ok(const pwr_persist_state_t *s);
/** False while a lockout write or delete is failing. */
bool pwr_persist_trip_ok(const pwr_persist_state_t *s);
/** Returns the committed energy total in mWh and whether the record is readable. */
bool pwr_persist_energy_reported(const pwr_persist_state_t *s, uint64_t *mwh);
