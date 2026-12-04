/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure control logic: relay, USB1, follow, countdown, trip latch and lockout, command execution, the one ordered
 * event ring, its applied-result tickets, and the state snapshot builder. No FreeRTOS, no GPIO, no NVS.
 * Output requests are fixed data in pwr_effects_t. The owner task applies them in this order: GPIO first,
 * then persistence, then publish.
 * Threading: nothing here locks. The event-ring and ticket functions are called by producers and the owner under
 * one short caller-held lock. The pwr_logic_* functions run only in the owner task, except
 * pwr_logic_emergency_request, which any task may call.
 * Owner: PWR logic. Contract: phase3-contract.md section 5 and products/pwr/API.md (power control,
 * commands, auto power-off, persistence, and protection).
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
 * Runs one event of one deferred owner write (E6) and reports whether the owner must attempt the write now.
 * REQUEST arms DUE at now_us, coalescing with work already held; DEFER parks it in RETRY_WAIT for one
 * interval; POLL moves RETRY_WAIT to DUE once due_us passes and reports DUE; DONE parks a failure in
 * RETRY_WAIT and latches failing, or clears to IDLE on success; CLEAR drops to IDLE silently. Pure: no I/O.
 */
bool pwr_retry_next(pwr_retry_t *r, pwr_retry_event_t ev, bool ok, int64_t now_us);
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
/** Requests an emergency trip (P7). Any task may call it. It never waits for the ring. */
void pwr_logic_emergency_request(pwr_logic_t *l);
/**
 * Copies the power fields of the store into the logic cache. It is a plain read: it changes no output, no countdown
 * value, and no follow coupling. Returns true when a field differs from the cached value.
 */
bool pwr_logic_settings_refresh(pwr_logic_t *l, const pwr_settings_t *settings);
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
/**
 * Returns the dedup key of one refused Touch command: its kind and its reason. The owner logs one refused command
 * once until a command that changes the state lets the next refusal log again.
 */
int pwr_refusal_key(pwr_cmd_kind_t kind, pwr_reason_t reason);
/**
 * Returns true when the owner must touch the state: a forced publish, a pending publish flag, or a visible snapshot
 * field that differs. Invisible fields (captured time, station IP, meter values, profile) never publish alone.
 */
bool pwr_snapshot_visible_changed(const pwr_snapshot_t *prev, const pwr_snapshot_t *next, bool publish_flag,
                                  bool force);
/**
 * Maps the Touch link state at the bind-hold threshold to the owner command, or false when no command applies.
 * A linked or lost link unbinds; an active hello round ignores the hold; every other state starts a bind.
 */
bool pwr_bind_hold_choice(pwr_touch_state_t state, pwr_cmd_kind_t *kind);

/** Kinds of the one ordered owner event. Every producer uses one of these; the owner applies them in ring order. */
typedef enum {
    PWR_EVENT_TOUCH_RX = 0,     /**< One ESP-NOW receive from the Panda Touch. */
    PWR_EVENT_TOUCH_HTTP_FRAME, /**< One fully received POST /cmd body. */
    PWR_EVENT_TOUCH_HTTP_STATUS,/**< One GET /get_power status barrier; it is also the HTTP contact. */
    PWR_EVENT_COMMAND,          /**< One native command from web, WebSocket, Home Assistant, or the button. */
    PWR_EVENT_DURATION_SET,     /**< One explicit countdown duration write; it carries no value and reloads the stored duration. */
    PWR_EVENT_OTA,              /**< One OTA gate request or release, in arrival order in its own reserved tail slot. */
    PWR_EVENT_EMERGENCY         /**< One emergency off; the producer puts it at the head of the ring. */
} pwr_event_kind_t;

/** Depth of the one ordered event ring: eight ordinary events, one reserved emergency head slot, and one reserved OTA tail slot. */
#define PWR_EVENT_DEPTH 10
/** Capacity for ordinary events: the two reserved slots of the emergency off and the OTA request stay outside it. */
#define PWR_EVENT_NORMAL_DEPTH 8
/** Capacity that includes the reserved OTA tail slot, so ordinary events cannot occupy it. */
#define PWR_EVENT_OTA_DEPTH (PWR_EVENT_NORMAL_DEPTH + 1)
/** Events one owner drain pass applies before it services the meter, protection, link timers, and publication again. */
#define PWR_EVENT_DRAIN_BUDGET 4
/** Bytes of one Touch payload: the largest declared AA payload and CRC position (259), zero padded. */
#define PWR_EVENT_BYTES 260
/** Ticket id of an event whose producer does not wait. */
#define PWR_TICKET_NONE 0xFFFFu
/** Number of applied-result tickets; one per ring position, because a ticket is held only while its event waits. */
#define PWR_TICKET_COUNT PWR_EVENT_DEPTH
/** Blob slots that carry Touch and HTTP payloads by value: one slot per admission, freed at pop. */
#define PWR_EVENT_BLOB_COUNT 4
/** No blob slot. */
#define PWR_BLOB_NONE 0xFFu

/** One ordered event. Every payload is by value; no pointer to a producer survives the admission call. */
typedef struct {
    pwr_event_kind_t kind;   /**< Event kind. */
    uint64_t sequence;       /**< Admission order under the ring lock. The ring order is the application order. */
    uint32_t epoch;          /**< Admission epoch at arrival, so a trip after the arrival refuses a stale Touch ON. */
    int64_t arrival_us;      /**< Producer or callback time; never a command deadline. */
    uint16_t ticket;         /**< Applied-result ticket, or PWR_TICKET_NONE. */
    uint32_t ticket_generation; /**< Ticket generation at admission. */
    uint8_t source[6];       /**< ESP-NOW transport source. Zero for HTTP events. */
    uint8_t destination[6];  /**< ESP-NOW transport destination. */
    uint32_t client_ip;      /**< HTTP events: client IPv4 in network order, 0 unknown. */
    uint8_t channel;         /**< Radio channel recorded at reception. */
    int8_t rssi;             /**< Receive signal strength. */
    uint32_t generation;     /**< Link generation published when the callback ran. */
    uint16_t length;         /**< ESP-NOW message length. */
    uint8_t frame_len;       /**< HTTP logical frame length: content_len & 0xff. */
    bool ota_active;         /**< PWR_EVENT_OTA: true holds the gate, false releases it. */
    uint32_t emergency_gen;  /**< PWR_EVENT_EMERGENCY: request generation that the owner acknowledges. */
    union {
        pwr_command_t command; /**< PWR_EVENT_COMMAND payload. */
        uint8_t blob;          /**< PWR_EVENT_TOUCH_RX or PWR_EVENT_TOUCH_HTTP_FRAME slot, or PWR_BLOB_NONE. */
    } payload;
} pwr_event_t;

/** The one ordered event ring. The caller serializes every access. Blob slots ride with it under the same lock. */
typedef struct {
    pwr_event_t items[PWR_EVENT_DEPTH]; /**< Events, oldest at head while count is positive. */
    uint8_t head;                       /**< Index of the oldest event. */
    uint8_t count;                      /**< Number of pending events. */
    uint64_t next_sequence;             /**< Next admission sequence. */
    uint8_t blobs[PWR_EVENT_BLOB_COUNT][PWR_EVENT_BYTES]; /**< Payload slots, zero-padded at admission. */
    uint8_t blob_used;                  /**< Bit per slot. */
} pwr_event_ring_t;

/** Phase of one applied-result ticket. */
typedef enum {
    PWR_TICKET_FREE = 0, /**< Unused. A late completion with an old generation is ignored. */
    PWR_TICKET_QUEUED,   /**< The event waits in the ring, or the owner applies it. */
    PWR_TICKET_APPLIED   /**< The owner applied the event; the result waits for the waiter. */
} pwr_ticket_state_t;

/** One applied-result ticket. A producer waits only as long as its own transport allows, then releases it. The
 * status barrier lives once in the pool, not in each ticket: HTTP /get_power is the only status waiter. */
typedef struct {
    pwr_ticket_state_t state; /**< Phase. */
    uint32_t generation;      /**< Incremented at every release, so a stale waiter cannot read a reused ticket. */
    pwr_result_t result;      /**< Result when state is PWR_TICKET_APPLIED. */
} pwr_ticket_t;

/** The applied-result tickets and the one status barrier. The caller serializes every access. */
typedef struct {
    pwr_ticket_t items[PWR_TICKET_COUNT];     /**< Ticket storage. */
    uint8_t barrier[PWR_TOUCH_STATUS_FRAME];  /**< Status barrier output, written only for the matching ticket. */
    uint16_t barrier_ticket;                  /**< Ticket the barrier belongs to. */
    uint32_t barrier_generation;              /**< Generation of the barrier ticket. */
} pwr_ticket_pool_t;

/** Clears the event ring and frees every blob slot. */
void pwr_event_ring_init(pwr_event_ring_t *r);
/** Returns the slot limit of one event kind: ordinary events stop at PWR_EVENT_NORMAL_DEPTH, each reserved kind adds its slot. */
unsigned pwr_event_ring_capacity(const pwr_event_t *ev);
/**
 * Appends one event at the tail and assigns its sequence. A Touch receive or HTTP frame takes one blob slot under
 * the same lock and copies at most blob_len zero-padded bytes into it; other events pass NULL and 0. A full pool
 * refuses admission like a full ring, and the emergency path never needs a slot. Returns false when no slot is free.
 */
bool pwr_event_ring_push(pwr_event_ring_t *r, pwr_event_t *ev, const uint8_t *blob, uint16_t blob_len);
/**
 * Puts one event at the head, so the owner applies it before the next queued event. An EMERGENCY may use the reserved
 * head slot; any other kind uses its own capacity. Blob events take a slot as in the tail push.
 * Returns false when no slot is free for that kind.
 */
bool pwr_event_ring_push_front(pwr_event_ring_t *r, pwr_event_t *ev, const uint8_t *blob, uint16_t blob_len);
/**
 * Copies the oldest event out and frees its blob slot. A blob event copies the slot into blob_out, which holds
 * PWR_EVENT_BYTES; other events leave it alone. Returns false when the ring is empty.
 */
bool pwr_event_ring_pop(pwr_event_ring_t *r, pwr_event_t *out, uint8_t *blob_out);
/** Returns the number of pending events. */
unsigned pwr_event_ring_count(const pwr_event_ring_t *r);

/** Clears every ticket. */
void pwr_ticket_pool_init(pwr_ticket_pool_t *p);
/** Reserves a free ticket and returns its id and generation. Returns false when all tickets are in use. */
bool pwr_ticket_reserve(pwr_ticket_pool_t *p, uint16_t *ticket, uint32_t *generation);
/** Completes a queued ticket with one result. A stale ticket generation is ignored. */
void pwr_ticket_complete(pwr_ticket_pool_t *p, uint16_t ticket, uint32_t generation, pwr_result_t result);
/** Completes a queued ticket with one 67-byte status frame. A stale ticket generation is ignored. */
void pwr_ticket_complete_status(pwr_ticket_pool_t *p, uint16_t ticket, uint32_t generation,
                                const uint8_t frame[PWR_TOUCH_STATUS_FRAME]);
/**
 * Reads a ticket without releasing it. Returns PWR_TICKET_APPLIED once and copies the result, or
 * PWR_TICKET_QUEUED while the owner still owes it. A stale id or generation returns PWR_TICKET_FREE.
 * A status read copies the one barrier frame only for the matching ticket generation, else zeros.
 */
pwr_ticket_state_t pwr_ticket_peek(pwr_ticket_pool_t *p, uint16_t ticket, uint32_t generation,
                                   pwr_result_t *result, uint8_t *status_out);
/** Releases a ticket after its waiter read the result or its transport wait ended. A stale generation is ignored. */
void pwr_ticket_release(pwr_ticket_pool_t *p, uint16_t ticket, uint32_t generation);

/**
 * Builds the one coherent snapshot at now_us from the owner state. The energy value is the live accumulator total;
 * the committed record only decides whether it is readable. Measurements are present only when fresh. The
 * energy_counting flag is false in the unknown counter mode. The Touch status and every other client read this result.
 */
void pwr_snapshot_build(const pwr_logic_t *l, const pwr_protect_t *p, const pwr_persist_state_t *ps,
                        const pwr_energy_t *e, const pwr_meter_view_t *mv, int64_t now_us, pwr_snapshot_t *out);
