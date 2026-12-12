/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure heater admission and driver-failure rules, request hub, and heater owner state machine of the Panda Breath.
 * It owns admission, the request queue deadlines, the completion slots, the 100 ms lease, and the fixed blower
 * postrun. It performs no I/O: the owner task applies breath_effects_t GPIO first and then publishes. Hardware
 * covers the thermal protection (bonded cutoff, self-limiting PTC, fuse), so the owner keeps normal control, not a
 * software thermal safety layer.
 * Owner: Breath product. Contract: contract.md sections 6.3, 6.4, 7.2, 8, and 10 slice 2; system contract 2 and 3.
 */
#include "breath_control_logic.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "breath_policy.h"
#include "breath_safety.h"
#include "breath_thermostat.h"

/** Clears one effect set. */
static void fx_clear(breath_effects_t *fx)
{
    memset(fx, 0, sizeof(*fx));
    fx->led_gpio = -1;
}

void breath_hub_init(breath_hub_t *hub)
{
    if (hub != NULL) {
        memset(hub, 0, sizeof(*hub));
    }
}

void breath_hub_set_kill_generation(breath_hub_t *hub, uint32_t generation)
{
    if (hub != NULL) {
        hub->kill_generation = generation;
    }
}

/** Frees a completion slot and advances its generation. */
static void slot_free(breath_slot_t *slot)
{
    slot->phase = BREATH_SLOT_FREE;
    slot->waiter = false;
    slot->generation++;
}

/** Completes the slot of a queued request. A waiter that left only lets the slot be reused. */
static void slot_complete(breath_hub_t *hub, const breath_queue_item_t *item, breath_result_t result)
{
    breath_slot_t *slot; /* Completion slot of the request. */

    if (item->slot == BREATH_SLOT_NONE || item->slot >= BREATH_SLOT_COUNT) {
        return;
    }
    slot = &hub->slots[item->slot];
    if (slot->generation != item->slot_generation) {
        return;
    }
    slot->result = result;
    slot->phase = BREATH_SLOT_DONE;
    if (!slot->waiter) {
        slot_free(slot);
    }
}

bool breath_hub_reserve(breath_hub_t *hub, uint16_t *slot, uint32_t *generation)
{
    unsigned i; /* Slot index. */

    if (hub == NULL || slot == NULL || generation == NULL) {
        return false;
    }
    for (i = 0; i < BREATH_SLOT_COUNT; i++) {
        if (hub->slots[i].phase == BREATH_SLOT_FREE) {
            hub->slots[i].phase = BREATH_SLOT_RESERVED;
            hub->slots[i].waiter = true;
            *slot = (uint16_t)i;
            *generation = hub->slots[i].generation;
            return true;
        }
    }
    return false;
}

void breath_hub_release(breath_hub_t *hub, uint16_t slot, uint32_t generation)
{
    breath_slot_t *entry; /* Slot under release. */

    if (hub == NULL || slot >= BREATH_SLOT_COUNT) {
        return;
    }
    entry = &hub->slots[slot];
    if (entry->generation != generation) {
        return;
    }
    switch (entry->phase) {
    case BREATH_SLOT_RESERVED:
    case BREATH_SLOT_DONE:
        slot_free(entry);
        break;
    case BREATH_SLOT_QUEUED:
    case BREATH_SLOT_EXECUTING:
        entry->waiter = false;
        break;
    case BREATH_SLOT_FREE:
    default:
        break;
    }
}

bool breath_hub_submit(breath_hub_t *hub, const breath_request_t *request, uint64_t now_us, uint16_t slot,
                       uint32_t generation, breath_result_t *rejected)
{
    breath_queue_item_t *item; /* New queue entry. */
    bool use_slot;             /* True when a waiter holds a reserved slot. */

    if (hub == NULL || request == NULL || rejected == NULL) {
        if (rejected != NULL) {
            *rejected = breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
        }
        return false;
    }
    use_slot = slot != BREATH_SLOT_NONE;
    if (use_slot) {
        if (slot >= BREATH_SLOT_COUNT || hub->slots[slot].generation != generation ||
            hub->slots[slot].phase != BREATH_SLOT_RESERVED) {
            *rejected = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_QUEUE_FULL);
            return false;
        }
    }
    if (hub->q_count >= BREATH_QUEUE_DEPTH) {
        *rejected = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_QUEUE_FULL);
        if (use_slot) {
            slot_free(&hub->slots[slot]);
        }
        return false;
    }
    item = &hub->q[(hub->q_head + hub->q_count) % BREATH_QUEUE_DEPTH];
    memset(item, 0, sizeof(*item));
    item->request = *request;
    item->queued_us = now_us;
    item->deadline_us = now_us + BREATH_CMD_DEADLINE_US;
    item->slot = slot;
    item->slot_generation = generation;
    item->admission_sequence = ++hub->next_sequence;
    item->kill_generation = hub->kill_generation;
    hub->q_count++;
    if (use_slot) {
        hub->slots[slot].phase = BREATH_SLOT_QUEUED;
    }
    return true;
}

bool breath_hub_next(breath_hub_t *hub, uint64_t now_us, breath_queue_item_t *out)
{
    breath_queue_item_t item; /* Entry taken from the ring. */
    breath_result_t rejected; /* Result for an expired or invalidated request. */

    if (hub == NULL || out == NULL) {
        return false;
    }
    while (hub->q_count > 0u) {
        item = hub->q[hub->q_head];
        hub->q_head = (uint8_t)((hub->q_head + 1u) % BREATH_QUEUE_DEPTH);
        hub->q_count--;
        if (item.kill_generation != hub->kill_generation) {
            rejected = breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_OTA);
            slot_complete(hub, &item, rejected);
            continue;
        }
        if (now_us > item.deadline_us) {
            rejected = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_EXPIRED);
            slot_complete(hub, &item, rejected);
            continue;
        }
        if (item.slot != BREATH_SLOT_NONE && item.slot < BREATH_SLOT_COUNT &&
            hub->slots[item.slot].generation == item.slot_generation) {
            hub->slots[item.slot].phase = BREATH_SLOT_EXECUTING;
        }
        *out = item;
        return true;
    }
    return false;
}

void breath_hub_finish(breath_hub_t *hub, const breath_queue_item_t *item, breath_result_t result)
{
    if (hub == NULL || item == NULL) {
        return;
    }
    slot_complete(hub, item, result);
}

breath_wait_t breath_hub_wait(breath_hub_t *hub, uint16_t slot, uint32_t generation, uint64_t queued_us,
                              uint64_t now_us, breath_result_t *out)
{
    breath_slot_t *entry; /* Slot under the ticket. */

    if (hub == NULL || out == NULL || slot >= BREATH_SLOT_COUNT) {
        if (out != NULL) {
            *out = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_EXPIRED);
        }
        return BREATH_WAIT_STALE;
    }
    entry = &hub->slots[slot];
    if (entry->generation != generation) {
        *out = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_EXPIRED);
        return BREATH_WAIT_STALE;
    }
    if (entry->phase == BREATH_SLOT_DONE) {
        *out = entry->result;
        slot_free(entry);
        return BREATH_WAIT_DONE;
    }
    if (entry->phase == BREATH_SLOT_FREE) {
        *out = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_EXPIRED);
        return BREATH_WAIT_STALE;
    }
    if (entry->phase == BREATH_SLOT_EXECUTING) {
        /* The owner started this request, so it completes on its own. The waiter deadline covers only a queued
         * request: a queued request older than BREATH_CMD_DEADLINE_US is refused, so it can never start late. */
        return BREATH_WAIT_PENDING;
    }
    if (now_us >= queued_us + BREATH_CMD_WAIT_US) {
        entry->waiter = false;
        *out = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_EXPIRED);
        return BREATH_WAIT_TIMEOUT;
    }
    return BREATH_WAIT_PENDING;
}

unsigned breath_hub_slots_used(const breath_hub_t *hub)
{
    unsigned used = 0; /* Number of non-free slots. */
    unsigned i;        /* Slot index. */

    if (hub == NULL) {
        return 0;
    }
    for (i = 0; i < BREATH_SLOT_COUNT; i++) {
        if (hub->slots[i].phase != BREATH_SLOT_FREE) {
            used++;
        }
    }
    return used;
}


/* ------------------------------------------------------------------------------------------------
 * Heater lease
 * ---------------------------------------------------------------------------------------------- */

void breath_lease_init(breath_heater_lease_t *lease)
{
    if (lease != NULL) {
        memset(lease, 0, sizeof(*lease));
    }
}

bool breath_lease_renew(breath_heater_lease_t *lease, uint64_t now_us, uint64_t cap_us)
{
    uint64_t expires; /* Requested expiry. */

    if (lease == NULL) {
        return false;
    }
    expires = now_us + BREATH_HEATER_LEASE_US;
    if (cap_us != 0u && cap_us < expires) {
        expires = cap_us;
    }
    if (expires <= now_us) {
        breath_lease_cancel(lease);
        return false;
    }
    lease->valid = true;
    lease->granted_us = now_us;
    lease->expires_us = expires;
    lease->renewals++;
    return true;
}

bool breath_lease_expired(const breath_heater_lease_t *lease, uint64_t now_us)
{
    return lease != NULL && lease->valid && now_us >= lease->expires_us;
}

void breath_lease_cancel(breath_heater_lease_t *lease)
{
    if (lease != NULL) {
        lease->valid = false;
        lease->expires_us = 0u;
    }
}

/* ------------------------------------------------------------------------------------------------
 * Operating state machine
 * ---------------------------------------------------------------------------------------------- */

/** Latches the first fault of this operation. A latch that is already set keeps its first cause. */
static void owner_latch(breath_owner_state_t *state, breath_fault_code_t fault)
{
    if (!state->safety.latched) {
        state->safety.latched = true;
        state->safety.fault = fault;
        state->fault_seq++;
    }
}

/** Anchors the fixed blower postrun at the actual heater-off time. */
static void owner_postrun_anchor(breath_owner_state_t *state, uint64_t off_us)
{
    state->postrun_active = true;
    state->postrun_start_us = off_us;
}

/** Starts the fixed blower postrun at now_us when none runs. A running postrun keeps its deadline. */
static void owner_postrun_start(breath_owner_state_t *state, uint64_t now_us)
{
    if (!state->postrun_active) {
        owner_postrun_anchor(state, now_us);
    }
}

/**
 * Returns true when an ISR heater-off is the normal end of the Dry deadline: the armed lease was capped at that
 * deadline, the sample stayed valid past it, and the physical stop is at or after it.
 */
static bool dry_deadline_stop(const breath_owner_state_t *state, uint64_t off_us, uint64_t sample_valid_until_us)
{
    return state->policy.dry_running && state->policy.dry_end_us != 0u &&
           state->lease.expires_us == state->policy.dry_end_us &&
           sample_valid_until_us > state->policy.dry_end_us &&
           off_us >= state->policy.dry_end_us;
}

/** Returns true when the owner reached the Dry deadline with a lease capped at that deadline. */
static bool dry_deadline_due(const breath_owner_state_t *state, uint64_t now_us)
{
    return state->policy.dry_running && state->policy.dry_end_us != 0u &&
           state->lease.expires_us == state->policy.dry_end_us && now_us >= state->policy.dry_end_us;
}

/**
 * Takes the unit off, in contract order: heater off, lease cancelled, disabled, drying cancelled, RAM latch
 * cleared, prerun reset. A driver or owner latch stays, because its cause lasts for the boot. The selected mode and a
 * running postrun deadline are kept. Nothing is written to NVS.
 */
static void owner_off(breath_owner_state_t *state, uint64_t now_us)
{
    if (state->heater_cmd) {
        /* The operator stop is also a heater-off transition: anchor the postrun at its actual time. */
        owner_postrun_anchor(state, now_us);
    }
    state->heater_cmd = false;
    breath_lease_cancel(&state->lease);
    breath_thermostat_stop(&state->thermostat, now_us);
    state->enabled = false;
    breath_owner_drying_stop(state);
    if (state->safety.fault != BREATH_FAULT_DRIVER && state->safety.fault != BREATH_FAULT_OWNER) {
        /* Driver and owner faults are boot-permanent: clearing them only re-latches a duplicate next pass. */
        breath_safety_clear(&state->safety);
    }
    state->safety_out = (breath_safety_out_t){0};
    state->safety_out.inhibit_code = BREATH_INHIBIT_CODE_NONE;
    state->safety_out.fault = BREATH_FAULT_CODE_NONE;
    state->blower_start_us = 0u;
    state->op = BREATH_OP_OFF;
    state->reason = BREATH_REASON_USER;
}

/**
 * Latches the first owner-observed fault, drops the heater command, and starts the postrun for a new fault or an
 * actual heater-off transition. A repeated report of an existing fault does not restart a finished postrun.
 */
static void owner_fail(breath_owner_state_t *state, breath_fault_code_t fault, uint64_t now_us)
{
    bool was_on = state->heater_cmd; /* The fault stops a running heater. */
    bool new_fault = !state->safety.latched; /* The first cause. */

    owner_latch(state, fault);
    state->heater_cmd = false;
    breath_lease_cancel(&state->lease);
    breath_thermostat_stop(&state->thermostat, now_us);
    if (new_fault || was_on) {
        owner_postrun_start(state, now_us);
    }
}

void breath_owner_init(breath_owner_state_t *state, uint64_t now_us)
{
    (void)now_us;
    if (state == NULL) {
        return;
    }
    memset(state, 0, sizeof(*state));
    state->selected = BREATH_MODE_AUTO;
    state->enabled = true;
    state->op = BREATH_OP_AUTO_WAIT;
    state->reason = BREATH_REASON_NO_PRINTER;
    breath_policy_init(&state->policy, &state->policy_out);
    breath_panel_init(&state->panel, NULL);
    breath_safety_init(&state->safety, &state->safety_out);
    breath_thermostat_init(&state->thermostat, &state->thermo_out);
    breath_lease_init(&state->lease);
    memset(&state->inputs, 0, sizeof(state->inputs));
    state->inputs.printer.tray_ams = -1;
    state->inputs.printer.tray_slot = -1;
    state->inputs.printer.bed_c = NAN;
    state->inputs.printer.bed_target_c = NAN;
    state->inputs.printer.nozzle_c = NAN;
    state->inputs.printer.nozzle_target_c = NAN;
    state->inputs.printer.chamber_c = NAN;
}

void breath_owner_set_mode(breath_owner_state_t *state, breath_mode_t mode, bool enabled, bool rearm,
                           uint64_t now_us)
{
    if (state == NULL) {
        return;
    }
    if (mode == BREATH_MODE_OFF) {
        /* A native Off is the Off path: the selected operating mode stays for the next enable. */
        owner_off(state, now_us);
        return;
    }
    if (state->selected == BREATH_MODE_DRY && mode != BREATH_MODE_DRY) {
        breath_owner_drying_stop(state);
    }
    state->selected = mode;
    state->enabled = enabled;
    if (enabled && mode != BREATH_MODE_OFF) {
        state->binding_block = false; /* An explicit mode command is a fresh start (contract 2.3). */
        if (mode == BREATH_MODE_ON || mode == BREATH_MODE_DRY) {
            /* An explicit On or Dry start also clears a printer job block; Auto still needs rearm (finding S7). */
            state->policy.job_error_block = false;
        }
    }
    if (rearm) {
        breath_policy_rearm(&state->policy);
    }
    if (!enabled) {
        owner_off(state, now_us);
    }
}

void breath_owner_set_enabled(breath_owner_state_t *state, bool enabled, bool rearm, uint64_t now_us)
{
    if (state == NULL) {
        return;
    }
    if (enabled) {
        state->enabled = true;
        state->binding_block = false;
        if (state->selected == BREATH_MODE_ON || state->selected == BREATH_MODE_DRY) {
            state->policy.job_error_block = false; /* An explicit On or Dry start clears the printer block (S7). */
        }
        if (rearm) {
            breath_policy_rearm(&state->policy);
        }
        return;
    }
    owner_off(state, now_us);
}

bool breath_owner_drying_start(breath_owner_state_t *state, uint8_t hours, uint64_t now_us)
{
    if (state == NULL || state->selected != BREATH_MODE_DRY || !state->enabled || hours == 0u) {
        return false;
    }
    if (state->policy.dry_running) {
        return true; /* Repeated start while running: never restart or extend (finding F12). */
    }
    state->policy.dry_running = true;
    state->policy.dry_start_us = now_us;
    state->policy.dry_end_us = now_us + (uint64_t)hours * 3600000000ull;
    state->binding_block = false; /* An explicit start is a fresh start. */
    state->policy.job_error_block = false; /* An explicit Dry start clears a printer error block (finding S7). */
    return true;
}

void breath_owner_drying_stop(breath_owner_state_t *state)
{
    if (state != NULL) {
        state->policy.dry_running = false;
        state->policy.dry_end_us = 0u;
    }
}

void breath_owner_state_record(const breath_owner_state_t *state, uint64_t now_us, breath_state_record_t *out)
{
    uint64_t left_us; /* Drying time left in microseconds. */

    if (state == NULL || out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->selected = state->selected;
    out->enabled = state->enabled;
    if (!state->policy.dry_running || state->selected != BREATH_MODE_DRY || !state->enabled ||
        state->policy.dry_end_us <= now_us) {
        return;
    }
    left_us = state->policy.dry_end_us - now_us;
    if (left_us < 1000000u) {
        return; /* The policy ends the timer on the next pass. */
    }
    out->dry_running = true;
    out->dry_left_s = (uint32_t)(left_us / 1000000u);
    out->dry_total_s = (uint32_t)((state->policy.dry_end_us - state->policy.dry_start_us) / 1000000u);
}

void breath_owner_restore(breath_owner_state_t *state, const breath_state_record_t *record, uint64_t now_us)
{
    uint64_t done_us; /* Drying time that ran before the restart. */

    if (state == NULL || record == NULL) {
        return;
    }
    state->selected = record->selected;
    state->enabled = record->enabled;
    if (!record->enabled) {
        state->op = BREATH_OP_OFF;
        state->reason = BREATH_REASON_USER;
        return;
    }
    if (record->dry_running && record->selected == BREATH_MODE_DRY) {
        done_us = (uint64_t)(record->dry_total_s - record->dry_left_s) * 1000000ull;
        state->policy.dry_running = true;
        state->policy.dry_end_us = now_us + (uint64_t)record->dry_left_s * 1000000ull;
        /* The start can lie before the boot. Only dry_end_us - dry_start_us is read, and the unsigned difference stays
         * the saved duration across the wrap. */
        state->policy.dry_start_us = now_us - done_us;
    }
}

breath_result_t breath_owner_batch_check(breath_owner_state_t *state, breath_owner_state_t *scratch,
                                         const breath_request_t *requests, size_t count,
                                         const breath_settings_t *settings, uint64_t now_us)
{
    size_t i; /* Request index. */

    if (state == NULL || scratch == NULL || settings == NULL || (count > 0u && requests == NULL)) {
        return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
    }
    *scratch = *state;
    scratch->inputs.settings = *settings;
    for (i = 0; i < count; i++) {
        switch (requests[i].cmd) {
        case BREATH_CMD_MODE:
            breath_owner_set_mode(scratch, requests[i].mode, requests[i].enable, requests[i].rearm, now_us);
            break;
        case BREATH_CMD_ENABLE:
            breath_owner_set_enabled(scratch, requests[i].enable, false, now_us);
            break;
        case BREATH_CMD_DRYING_START:
            /* Drying requires Dry mode switched on; the hours come from the candidate settings of this change. */
            if (scratch->selected != BREATH_MODE_DRY || !scratch->enabled) {
                return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_NOT_DRY);
            }
            if (!breath_owner_drying_start(scratch, breath_dry_hours(&settings->dry), now_us)) {
                return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
            }
            break;
        case BREATH_CMD_DRYING_STOP:
            breath_owner_drying_stop(scratch);
            break;
        case BREATH_CMD_NONE:
        case BREATH_CMD_FILTER_RESET:
        case BREATH_CMD_CHANGE:
        default:
            return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
        }
    }
    return breath_result_make(BREATH_STATUS_OK, BREATH_REASON_COMPLETED);
}

void breath_owner_ota_cancel(breath_owner_state_t *state, uint64_t now_us)
{
    if (state == NULL) {
        return;
    }
    if (state->heater_cmd) {
        /* The OTA stop is a heater-off transition: anchor the postrun at the actual time. */
        owner_postrun_anchor(state, now_us);
    }
    state->enabled = false;
    state->heater_cmd = false;
    breath_lease_cancel(&state->lease);
    breath_thermostat_stop(&state->thermostat, now_us);
    breath_owner_drying_stop(state);
    state->op = BREATH_OP_UPDATE;
    state->reason = BREATH_REASON_UPDATE;
}

void breath_owner_arm_refused(breath_owner_state_t *state, bool ota, uint64_t now_us)
{
    if (state == NULL) {
        return;
    }
    state->heater_cmd = false;
    breath_lease_cancel(&state->lease);
    breath_thermostat_stop(&state->thermostat, now_us);
    if (!ota) {
        owner_fail(state, BREATH_FAULT_STALE, now_us);
    } else {
        owner_postrun_start(state, now_us);
    }
}

void breath_owner_driver_failed(breath_owner_state_t *state, uint64_t now_us)
{
    if (state == NULL) {
        return;
    }
    owner_fail(state, BREATH_FAULT_DRIVER, now_us);
}

bool breath_owner_driver_failoff_required(breath_output_fault_t failed)
{
    /* A failed blower write may leave the blower high; an unknown failure also refuses to leave any output high. */
    return failed != BREATH_OUTPUT_FAULT_HEATER && failed != BREATH_OUTPUT_FAULT_LED;
}

bool breath_owner_driver_failoff_run(breath_output_fault_t failed, const breath_failoff_ops_t *ops)
{
    if (ops == NULL) {
        return false;
    }
    if (breath_owner_driver_failoff_required(failed)) {
        if (ops->all_off != NULL) {
            ops->all_off();
        }
        return true;
    }
    if (ops->heater_off != NULL) {
        ops->heater_off();
    }
    return false;
}

void breath_owner_step(breath_owner_state_t *state, const breath_owner_inputs_t *inputs, uint64_t now_us,
                       breath_effects_t *fx)
{
    breath_safety_inputs_t safety_in = {0}; /* Safety inputs of this pass. */
    bool pass_valid;                        /* Every heat-authorizing check passed. */
    bool heat_wanted;                       /* The policy, thermostat, and admission request heat. */
    bool admitted;                          /**< The binding and the printer reconnect wait admit heat. */
    bool blower_needed;                     /* Airflow of this pass. */
    bool heater_on;                         /* Applied heater command of this pass. */
    bool blower_on;                         /* Applied blower command of this pass. */
    bool prerun_ok;                         /* The blower pre-run completed. */

    if (state == NULL || fx == NULL) {
        return;
    }
    fx_clear(fx);
    if (inputs == NULL) {
        static const breath_owner_inputs_t none = {0}; /* No inputs: every admission check fails. */
        inputs = &none;
    }
    state->inputs = *inputs;

    /* The panel is the operator path: a debounced key request goes through the same owner commands. */
    {
        breath_panel_out_t panel_out; /* Debounced request and hotspot hold. */

        breath_panel_step(&state->panel, inputs->panel_pressed_mask, state->enabled, now_us, &panel_out);
        fx->hotspot_request = panel_out.hotspot_request;
        if (panel_out.have_request) {
            if (panel_out.request.cmd == BREATH_CMD_MODE) {
                breath_owner_set_mode(state, panel_out.request.mode, panel_out.request.enable,
                                      panel_out.request.rearm, now_us);
            } else if (panel_out.request.cmd == BREATH_CMD_ENABLE) {
                breath_owner_set_enabled(state, panel_out.request.enable, false, now_us);
            }
        }
    }

    /* An OTA start cancels the active session and requires a fresh operator start (finding F11). */
    if (inputs->ota_active && state->enabled) {
        breath_owner_ota_cancel(state, now_us);
    }
    /* Removing a printer binding stops the session; a new explicit start is required (contract 2.3, finding F6). */
    if (state->binding_bound && !inputs->printer.bound) {
        if (state->heater_cmd) {
            owner_postrun_anchor(state, now_us);
        }
        state->heater_cmd = false;
        breath_lease_cancel(&state->lease);
        breath_thermostat_stop(&state->thermostat, now_us);
        breath_owner_drying_stop(state);
        state->binding_block = true;
    }
    state->binding_bound = inputs->printer.bound;

    /*
     * 1. Reconcile an ISR heater-off record before any new arm. The driver resets its count when the owner consumes
     * it, so every nonzero count is a new record.
     */
    if (inputs->isr_off_seq != 0u) {
        uint64_t isr_us = inputs->isr_off_us != 0u ? inputs->isr_off_us : now_us; /**< Physical off time. */
        uint64_t off_us = isr_us <= now_us ? isr_us : now_us; /**< Interval anchor; a later ISR time is clamped so no
                                                                 interval underflows. */

        if (state->heater_cmd) {
            /* The stop is classified at its physical time: the ISR can fire after the pass time, at the Dry deadline. */
            if (dry_deadline_stop(state, isr_us, inputs->sample_valid_until_us)) {
                /* The Dry deadline is a normal stop, not a stale-sample fault. */
                state->heater_cmd = false;
                breath_lease_cancel(&state->lease);
                breath_thermostat_stop(&state->thermostat, off_us);
                owner_postrun_anchor(state, off_us);
            } else {
                owner_fail(state, BREATH_FAULT_STALE, off_us);
            }
        }
    }
    /* 2. An expired lease is a fault, except at the normal Dry deadline. */
    if (state->heater_cmd && breath_lease_expired(&state->lease, now_us)) {
        if (dry_deadline_due(state, now_us)) {
            state->heater_cmd = false;
            breath_lease_cancel(&state->lease);
            breath_thermostat_stop(&state->thermostat, now_us);
            owner_postrun_anchor(state, now_us);
        } else {
            owner_fail(state, BREATH_FAULT_LEASE, now_us);
        }
    }

    safety_in.chamber = &inputs->chamber;
    safety_in.element = &inputs->element;
    safety_in.heater_commanded = state->heater_cmd;
    safety_in.blower_commanded = state->blower_cmd;
    safety_in.enabled = state->enabled;
    safety_in.strap_ok = inputs->strap_ok;
    safety_in.driver_ok = inputs->driver_ok;
    safety_in.owner_ok = inputs->deadline_ready && inputs->watchdog_ready;
    safety_in.ota_active = inputs->ota_active;
    breath_safety_step_ex(&state->safety, &safety_in, now_us, &state->safety_out);
    if (state->safety_out.latch_new) {
        /* Every fault does the same thing: heater off, cancel the lease, then the fixed postrun. */
        state->fault_seq++;
        state->heater_cmd = false;
        breath_lease_cancel(&state->lease);
        breath_thermostat_stop(&state->thermostat, now_us);
        owner_postrun_start(state, now_us);
    }

    /* Continuous healthy printer data: eligible demand resumes only after BREATH_PRINTER_RECONNECT_US. */
    if (inputs->printer.bound) {
        if (!inputs->printer.live) {
            state->healthy_running = false;
        } else if (!state->healthy_running) {
            state->healthy_running = true;
            state->healthy_since_us = now_us;
        }
    } else {
        state->healthy_running = false;
    }

    /* 3. Policy, then thermostat. */
    state->op = breath_policy_step(&inputs->settings, &inputs->printer, &inputs->chamber, state->selected,
                                   state->enabled, now_us, &state->policy, &state->policy_out);
    state->reason = state->policy_out.reason;
    breath_thermostat_step(&state->thermostat, state->policy_out.target_c,
                           state->policy_out.demand == BREATH_DEMAND_HEAT, &inputs->chamber, now_us,
                           &state->thermo_out);

    pass_valid = state->safety_out.heat_allowed;
    if (pass_valid) {
        uint64_t lease_cap = state->policy.dry_running ? state->policy.dry_end_us : 0u; /* Dry deadline or none. */

        (void)breath_lease_renew(&state->lease, now_us, lease_cap);
    } else {
        breath_lease_cancel(&state->lease);
    }

    /* 4. Heat decision. A fault, a hold, or a missing admission check refuses heat; the thermostat owns the band. */
    admitted = !state->binding_block &&
               (!inputs->printer.bound ||
                (state->healthy_running && now_us - state->healthy_since_us >= BREATH_PRINTER_RECONNECT_US));
    heat_wanted = pass_valid && state->policy_out.demand == BREATH_DEMAND_HEAT && admitted &&
                  state->thermo_out.heat_request;
    if (pass_valid && state->policy_out.demand == BREATH_DEMAND_HEAT && !admitted) {
        /* The owner refused admission: publish a visible hold, not the policy's heating state. */
        state->op = BREATH_OP_HOLD;
        state->reason = state->binding_block ? BREATH_REASON_REARM : BREATH_REASON_RECONNECT;
        state->policy_out.has_inhibit = true;
        state->policy_out.inhibit = state->binding_block ? BREATH_INHIBIT_CODE_REARM : BREATH_INHIBIT_CODE_RECONNECT;
    }
    if (state->heater_cmd && !heat_wanted) {
        /* The actual heater-off time anchors the fixed postrun. */
        breath_thermostat_stop(&state->thermostat, now_us);
        owner_postrun_anchor(state, now_us);
    }
    if (state->postrun_active && now_us - state->postrun_start_us >= BREATH_BLOWER_POSTRUN_US) {
        state->postrun_active = false;
    }

    /* The blower runs for heat, for policy filtration, and for the postrun. HEAT demand alone never holds it. */
    blower_needed = heat_wanted || state->policy_out.demand == BREATH_DEMAND_FILTER || state->postrun_active;
    if (blower_needed && state->blower_start_us == 0u) {
        state->blower_start_us = now_us;
    }
    if (!blower_needed) {
        state->blower_start_us = 0u;
    }
    blower_on = blower_needed;
    prerun_ok = state->blower_cmd && state->blower_start_us != 0u &&
                now_us - state->blower_start_us >= BREATH_HEATER_PRERUN_US;
    heater_on = heat_wanted && prerun_ok && state->lease.valid && !state->safety.latched;
    if (heater_on) {
        state->postrun_active = false; /* Heat wants the blower anyway; the next off transition re-anchors. */
    }
    state->heater_cmd = heater_on;
    /* The heater level is part of every pass, so an abort or a lease fault turns it off in the same pass. */
    fx->heater_set = true;
    fx->heater_on = heater_on;
    fx->heater_deadline_us = heater_on ? state->lease.expires_us : 0u;
    fx->heater_arm_generation = inputs->kill_generation;
    fx->heater_reconciled_seq = 0u; /* The driver record is consumed; a later ISR bump refuses this arm. */
    fx->heater_lease = heater_on;
    fx->heater_lease_us = heater_on ? BREATH_HEATER_LEASE_US : 0u;
    state->blower_cmd = blower_on;
    fx->blower_set = true;
    fx->blower_on = blower_on;
    fx->blower_deadline_us = blower_on ? now_us + BREATH_HEATER_LEASE_US + BREATH_POSTRUN_MAX_US : 0u;

    /* 5. LED states with the contract 4 priorities; the panel rule is the only LED engine. */
    {
        const breath_panel_led_input_t leds_in = {
            .mode = state->selected,
            .enabled = state->enabled,
            .ota_active = inputs->ota_active,
            .printer_problem = inputs->printer.bound && !inputs->printer.live,
            .hotspot_on = inputs->ap_blink,
            .heater_on = heater_on,
            .blower_on = blower_on,
            .owner_ok = inputs->deadline_ready && inputs->watchdog_ready,
        };

        breath_panel_leds(&leds_in, state->leds);
        memcpy(fx->leds, state->leds, sizeof(fx->leds));
        fx->leds_set = true;
    }
    if (inputs->ota_active) {
        state->op = BREATH_OP_UPDATE;
        state->reason = BREATH_REASON_UPDATE;
    }
    fx->cooling = state->postrun_active;
    if (state->safety.latched) {
        state->op = BREATH_OP_FAULT;
        state->reason = BREATH_REASON_NATIVE_NONE;
    } else if (state->postrun_active) {
        state->op = BREATH_OP_COOLDOWN;
        state->reason = BREATH_REASON_COOLDOWN;
    } else if (heater_on) {
        state->op = BREATH_OP_HEATING;
        state->reason = BREATH_REASON_RISING;
    }
}

void breath_owner_project(const breath_owner_state_t *state, const breath_project_extra_t *extra, uint64_t now_us,
                          breath_snapshot_t *out)
{
    const breath_project_extra_t none = {0}; /* Fallback when the caller passes no extra values. */
    float filter_life_h;                     /* Configured filter life in hours. */

    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (state == NULL) {
        return;
    }
    if (extra == NULL) {
        extra = &none;
    }
    out->mode = state->selected == BREATH_MODE_OFF || !state->enabled ? BREATH_MODE_OFF : state->selected;
    out->selected = state->selected;
    out->enabled = state->enabled;
    out->op = state->op;
    out->reason = state->reason;
    out->have_inhibit = state->safety_out.inhibit || state->policy_out.has_inhibit;
    out->inhibit = state->safety_out.inhibit ? state->safety_out.inhibit_code : state->policy_out.inhibit;
    out->target.valid = state->policy_out.target_c > 0;
    out->target.eff_c = state->policy_out.target_c;
    out->target.src = state->policy_out.src;
    out->target.class_valid = state->policy_out.cls_valid;
    out->target.class_c = state->policy_out.cls_target_c;
    out->chamber = state->inputs.chamber;
    out->element = state->inputs.element;
    out->heater_on = state->heater_cmd;
    out->blower_on = state->blower_cmd;
    out->dry.target_c = breath_dry_target_c(&state->inputs.settings.dry);
    out->dry.running = state->policy.dry_running;
    if (state->policy.dry_running) {
        out->dry.have_total = true;
        out->dry.total_s = (uint32_t)((state->policy.dry_end_us - state->policy.dry_start_us) / 1000000u);
        if (state->policy.dry_end_us > now_us) {
            out->dry.have_left = true;
            out->dry.left_s = (uint32_t)((state->policy.dry_end_us - now_us) / 1000000u);
        }
    }
    if (state->policy.purge_running && state->policy.purge_end_us > now_us) {
        out->have_purge_left = true;
        out->purge_left_s = (uint32_t)((state->policy.purge_end_us - now_us) / 1000000u);
    }
    if (state->postrun_active) {
        uint64_t elapsed_us = now_us - state->postrun_start_us; /* Postrun time that already ran. */
        uint64_t left_us = elapsed_us < BREATH_BLOWER_POSTRUN_US ? BREATH_BLOWER_POSTRUN_US - elapsed_us : 0u; /* Rest. */

        out->have_cool = true;
        out->cool_left_s = (uint32_t)((left_us + 999999u) / 1000000u); /* Rounded up: 0 only at the end. */
    }
    snprintf(out->material.name, sizeof(out->material.name), "%s", state->inputs.printer.material);
    out->material.cls = state->policy_out.cls_valid ? state->policy_out.cls : BREATH_CLASS_OTHER;
    out->material.heat = state->policy_out.cls_valid && state->inputs.settings.classes[state->policy_out.cls].heat;
    out->material.cls_target_c = state->policy_out.cls_target_c;
    out->material.meta = state->inputs.printer.meta;
    out->material.job_lock = state->policy.job_lock;
    out->material.job_count = state->policy.job_class_count;
    memcpy(out->material.job, state->policy.job_classes, sizeof(out->material.job));
    out->filter.used_valid = extra->filter_used_valid;
    out->filter.used_h = (float)((double)extra->filter_used_s / 3600.0);
    out->filter.left_valid = extra->filter_used_valid;
    /* The remaining time and the due flag are derived runtime values; the configured life stays in the settings. */
    filter_life_h = (float)state->inputs.settings.filter_life_h;
    out->filter.left_h = filter_life_h > out->filter.used_h ? filter_life_h - out->filter.used_h : 0.0f;
    out->filter.due = extra->filter_used_valid && out->filter.used_h >= filter_life_h;
    out->filter.persist_ok = extra->filter_persist_ok;
    out->fault.latched = state->safety.latched;
    out->fault.code = state->safety.fault;
    out->fault.have_seq = state->fault_seq != 0u;
    out->fault.seq = state->fault_seq;
    out->relay_rev_valid = state->inputs.printer.relay_rev_valid;
    out->relay_rev = state->inputs.printer.relay_rev;
    memcpy(out->leds, state->leds, sizeof(out->leds));
    out->boot_id = extra->boot_id;
    out->seq = extra->seq;
    out->point = extra->point;
}

bool breath_snapshot_changed(const breath_snapshot_t *a, const breath_snapshot_t *b)
{
    unsigned i; /* LED index. */

    if (a == NULL || b == NULL) {
        return a != b;
    }
    if (a->mode != b->mode || a->selected != b->selected || a->enabled != b->enabled || a->op != b->op ||
        a->reason != b->reason || a->have_inhibit != b->have_inhibit || a->inhibit != b->inhibit ||
        a->target.valid != b->target.valid || a->target.eff_c != b->target.eff_c ||
        a->target.src != b->target.src || a->heater_on != b->heater_on || a->blower_on != b->blower_on ||
        a->dry.running != b->dry.running || a->chamber.valid != b->chamber.valid ||
        a->element.valid != b->element.valid || strcmp(a->material.name, b->material.name) != 0 ||
        a->material.cls != b->material.cls || a->material.meta != b->material.meta ||
        a->material.job_lock != b->material.job_lock || a->filter.used_valid != b->filter.used_valid ||
        a->filter.due != b->filter.due || a->filter.persist_ok != b->filter.persist_ok ||
        a->fault.latched != b->fault.latched || a->fault.code != b->fault.code ||
        a->fault.seq != b->fault.seq || a->relay_rev_valid != b->relay_rev_valid ||
        a->relay_rev != b->relay_rev || a->seq != b->seq) {
        return true;
    }
    for (i = 0; i < BREATH_LED_COUNT_MASK; i++) {
        if (a->leds[i] != b->leds[i]) {
            return true;
        }
    }
    return false;
}
