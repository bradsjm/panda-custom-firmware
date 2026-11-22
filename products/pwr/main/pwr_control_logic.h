/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure control logic: relay, USB1, follow, countdown, trip latch and lockout, command execution, the command
 * queue with deadlines, the completion slots, and the state snapshot builder. No FreeRTOS, no GPIO, no NVS.
 * Output requests are fixed data in pwr_effects_t. The owner task applies them in this order: GPIO first,
 * then persistence, then publish.
 * Threading: nothing here locks. The queue and slot functions (pwr_hub_*) are called by producers and the owner
 * under one short caller-held lock. The pwr_logic_* functions run only in the owner task, except
 * pwr_logic_emergency_request, which any task may call.
 * Owner: PWR logic. Contract: phase3-contract.md section 5, DESIGN.md sections 6.1 to 6.7.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "pwr_meter_logic.h"
#include "pwr_persist.h"
#include "pwr_protect.h"
#include "pwr_touch_logic.h"
#include "pwr_types.h"

/** Returns a result with status and reason. */
pwr_result_t pwr_result_make(uint16_t status, pwr_reason_t reason);
/**
 * Returns true when the owner must flush the due records before it reports result. True only for a successful
 * command that changed the relay: an off write is due at once, and its outcome is part of the result.
 */
bool pwr_command_commit_first(pwr_result_t result, const pwr_effects_t *fx);
/**
 * Returns the result of a command after the owner applied fx and flushed the due writes. relay_off_ok is
 * pwr_persist_relay_ok() after the flush; energy_ok and settings_ok are the outcomes of an energy reset and a
 * settings save. A successful command becomes 503 PERSIST_FAILED when a required write failed. A failed on
 * write is not an error: the relay is on and the record retries.
 */
pwr_result_t pwr_command_final_result(pwr_result_t result, const pwr_effects_t *fx, bool relay_off_ok,
                                      bool energy_ok, bool settings_ok);

/** Initializes the logic from settings and the boot records and applies the boot policy into l->boot_effects. */
void pwr_logic_init(pwr_logic_t *l, const pwr_settings_t *settings, const pwr_boot_records_t *records, int64_t now_us);
/**
 * Executes one command. fx is cleared first. Any pending emergency is processed before the command, so a
 * command admitted before that trip cannot pass it. Returns the result. A relay_set(off) or other change that
 * must persist sets fx flags; the caller turns a failed off write into PWR_REASON_PERSIST_FAILED.
 */
pwr_result_t pwr_logic_command(pwr_logic_t *l, const pwr_command_t *cmd, int64_t now_us, pwr_effects_t *fx);
/** Runs the time rules: pending emergency and the countdown. fx is cleared first. Never switches the relay on. */
void pwr_logic_tick(pwr_logic_t *l, int64_t now_us, pwr_effects_t *fx);
/** Sets or clears pause reason bits. PWR_PAUSE_OTA also closes or opens the OTA gate. */
void pwr_logic_pause(pwr_logic_t *l, uint32_t reason, bool set, int64_t now_us);
/** Latches a trip, switches the relay off, and records the effects into fx (not cleared here). Keeps the first latched reason. */
void pwr_logic_trip(pwr_logic_t *l, const pwr_trip_request_t *req, int64_t now_us, pwr_effects_t *fx);
/** Requests an emergency trip (P7). Any task may call it. It never waits for the queue. */
void pwr_logic_emergency_request(pwr_logic_t *l);
/** Applies a changed settings record that already passed the OTA gate. fx is cleared first. */
void pwr_logic_apply_settings(pwr_logic_t *l, const pwr_settings_t *settings, int64_t now_us, pwr_effects_t *fx);
/** Stores a stock control value; >3 is an ignored successful no-op. */
void pwr_logic_countdown_set(pwr_logic_t *l, uint8_t control, pwr_effects_t *fx);
/** Sets duration and left without changing control or the second tick phase. */
void pwr_logic_countdown_duration(pwr_logic_t *l, uint32_t seconds, pwr_effects_t *fx);
/**
 * Applies one decoded Touch action without native deadlines or native follow side effects.
 * Returns the stock handler result; credentials and record persistence stay in the adapter.
 */
int pwr_logic_touch_action(pwr_logic_t *l, const pwr_touch_action_t *action,
                           uint32_t observed_trip_epoch, int64_t now_us, pwr_effects_t *fx);

/** Encodes one runtime checkpoint: version, control, bed, nozzle, and a little-endian u32 time left. */
void pwr_runtime_encode(const pwr_runtime_t *r, uint8_t out[PWR_RUNTIME_BLOB_LEN]);
/** Decodes one runtime checkpoint; a short, other-version, or out-of-range blob is PWR_REC_MISSING or PWR_REC_ERROR. */
pwr_rec_state_t pwr_runtime_decode(const uint8_t *data, size_t n, pwr_runtime_t *out);

/** Phase of one completion slot. */
typedef enum {
    PWR_SLOT_FREE = 0,  /**< Unused. */
    PWR_SLOT_RESERVED,  /**< Held by a producer, not queued yet. */
    PWR_SLOT_QUEUED,    /**< Queued with a command. */
    PWR_SLOT_EXECUTING, /**< The owner executes the command. */
    PWR_SLOT_DONE       /**< Completed, result waiting for the waiter. */
} pwr_slot_phase_t;

/** One completion slot. */
typedef struct {
    pwr_slot_phase_t phase; /**< Phase. */
    uint32_t generation;    /**< Incremented at every release, so a stale ticket cannot read a reused slot. */
    bool waiter;            /**< True while a waiter still references the slot. */
    pwr_result_t result;    /**< Result when phase is PWR_SLOT_DONE. */
} pwr_slot_t;

/** The command queue and completion slots. */
typedef struct {
    pwr_slot_t slots[PWR_SLOT_COUNT];        /**< Completion slots. */
    pwr_command_t q[PWR_QUEUE_DEPTH];        /**< Ring of queued commands. */
    uint8_t q_head;                          /**< Index of the oldest command. */
    uint8_t q_count;                         /**< Number of queued commands. */
    uint64_t next_sequence;                  /**< Next admission sequence. */
    uint32_t trip_generation;                /**< Admission epoch that new admissions observe (pwr_logic_t.admission_epoch). */
} pwr_hub_t;

/** Outcome of one wait poll. */
typedef enum {
    PWR_WAIT_PENDING = 0, /**< Not complete and the wait time is not over: poll again. */
    PWR_WAIT_DONE,        /**< Complete: *out holds the result and the slot was released. */
    PWR_WAIT_TIMEOUT,     /**< Wait over: *out holds 202 pending or 503 expired and the waiter released its reference. */
    PWR_WAIT_STALE        /**< The ticket does not match the slot: *out holds 503 expired. */
} pwr_wait_t;

/** Clears the hub. */
void pwr_hub_init(pwr_hub_t *h);
/** Sets the admission epoch that new admissions observe. The owner publishes pwr_logic_t.admission_epoch after every logic call and at boot. */
void pwr_hub_set_trip_generation(pwr_hub_t *h, uint32_t generation);
/** Reserves a slot for a waiting producer. Returns false when no slot is free. */
bool pwr_hub_reserve(pwr_hub_t *h, uint16_t *slot, uint32_t *generation);
/**
 * Releases a reservation that was never submitted, or the waiter reference of a slot. A completed or free
 * slot is reclaimed here only when the owner no longer references it.
 */
void pwr_hub_release(pwr_hub_t *h, uint16_t slot, uint32_t generation);
/**
 * Admits a command. slot is PWR_SLOT_NONE for a producer that does not wait. Returns false with *rejected set to
 * 503 busy when the queue is full, and then releases the reservation. Sets the deadline 400 ms after now_us.
 */
bool pwr_hub_submit(pwr_hub_t *h, pwr_cmd_kind_t kind, pwr_cmd_source_t source, bool on, uint32_t seconds,
                    int64_t now_us, uint16_t slot, uint32_t generation, pwr_result_t *rejected);
/** Pops the next command that has not expired. Expired commands complete with 503 and change nothing. Returns false when none. */
bool pwr_hub_next(pwr_hub_t *h, int64_t now_us, pwr_command_t *out);
/** Completes the command the owner executed. A late completion after the waiter left only reclaims the slot. */
void pwr_hub_finish(pwr_hub_t *h, const pwr_command_t *cmd, pwr_result_t result);
/** Polls the waiter of a submitted command at now_us. queued_at_us is the admission time of the command. */
pwr_wait_t pwr_hub_wait(pwr_hub_t *h, uint16_t slot, uint32_t generation, int64_t queued_at_us, int64_t now_us,
                        pwr_result_t *out);
/** Returns the number of slots in use. */
unsigned pwr_hub_slots_used(const pwr_hub_t *h);

/**
 * Builds the one coherent snapshot at now_us from the owner state. The energy value is the live accumulator total;
 * the committed record only decides whether it is readable. Measurements are present only when fresh. The
 * energy_counting flag is false in the unknown counter mode. The Touch status and every other client read this result.
 */
void pwr_snapshot_build(const pwr_logic_t *l, const pwr_protect_t *p, const pwr_persist_state_t *ps,
                        const pwr_energy_t *e, const pwr_meter_view_t *mv, int64_t now_us, pwr_snapshot_t *out);
