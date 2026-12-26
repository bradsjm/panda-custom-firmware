/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Breath output owner. The task owns the pure state machine, the request queue, the completion slots, the
 * 20 ms sample loop, the snapshot view, and the task-watchdog subscription. It applies effects GPIO first and
 * publishes only after the GPIO calls. The OTA hook bumps the kill generation and drives the heater and LEDs low
 * before it waits for the owner. At start it restores the saved operating state; a low-priority saver task writes
 * each new operating state, so the owner never waits for flash.
 * Owner: Breath product. Contract: contract.md sections 6.1, 6.4, 6.5, 6.6, 7.2, and 10 slice 3.
 */
#include "breath_control.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "pd.h"

#include "breath_board.h"
#include "breath_control_logic.h"
#include "breath_change.h"
#include "breath_policy.h"
#include "breath_inputs.h"
#include "breath_sensor_logic.h"
#include "breath_settings.h"
#include "breath_outputs.h"
#include "breath_printer.h"
#include "breath_store.h"
#include "breath_history.h"

/** Log tag of the owner. */
static const char *TAG = "breath_ctl";
/**
 * Owner task stack in bytes: the state machine, one snapshot build, one log line, and one settings commit of a change.
 * The commit holds two pd_settings_t copies and no JSON, because the change is applied through a typed mutation. Lower
 * this value only after a stack high-water measurement on the device.
 */
#define OWNER_STACK 6144
/** Owner task priority. */
#define OWNER_PRIORITY 5
/** Longest wait for the first owner pass in milliseconds. */
#define START_WAIT_MS 1000
/** Largest number of queued requests that the owner executes in one pass. */
#define REQUESTS_PER_PASS 4
/** State saver stack in bytes: one NVS blob write of the 15-byte record and one warning log line. */
#define SAVER_STACK 3072
/** State saver priority: below the owner, so the owner preempts the NVS work outside the flash calls. */
#define SAVER_PRIORITY 2

/** Snapshot of the owner data that the HTTP task copies. */
typedef struct {
    uint32_t sequence;                              /**< Publication sequence. */
    bool ota_active;                                /**< OTA admission state. */
    breath_snapshot_t native;                       /**< Applied native snapshot. */
    pd_printer_snapshot_t printer;                  /**< Printer snapshot of the same pass. */
    pd_relay_status_t relay;                        /**< Relay status of the same pass. */
} owner_view_t;

/** Lock of the request queue and the completion slots. */
static SemaphoreHandle_t s_hub_lock;
/** Lock of the published view. */
static SemaphoreHandle_t s_view_lock;
/** Binary semaphore that wakes the owner for a request or an OTA change. */
static SemaphoreHandle_t s_wake;
/** Binary semaphore that the owner gives after the first pass and after each OTA change. */
static SemaphoreHandle_t s_ack;
/** One binary semaphore per completion slot, given by the owner after it finishes that slot. */
static SemaphoreHandle_t s_slot_done[BREATH_SLOT_COUNT];
/** Owner task handle, NULL before the start and after a failed creation. */
static TaskHandle_t s_task;

/** Request queue and completion slots. Guarded by s_hub_lock. */
static breath_hub_t s_hub;
/** Operating state machine and its lease. Owner task only. */
static breath_owner_state_t s_owner;
/** Candidate owner state of one change check. Owner task only; file scope because the owner stack is small. */
static breath_owner_state_t s_scratch;
/** Candidate settings record of one change check. Owner task only; file scope because the owner stack is small. */
static pd_settings_t s_change_settings;
/** Owner state that breath_change_requests reads for one change. Owner task only; file scope for the same reason. */
static breath_snapshot_t s_change_current;
/** Graph ring. Written by the owner task under s_view_lock, read by other tasks under s_view_lock. */
static breath_history_t s_history;
/** Fault list of this boot. Written by the owner task under s_view_lock, read by other tasks under s_view_lock. */
static breath_faults_record_t s_faults;
/** Boot identifier. */
static uint32_t s_boot_id;
/** Latest graph point, copied into the live native snapshot. Owner task only. */
static breath_point_t s_last_point;
/** Filter usage and checkpoint state. Owner task only. */
static breath_filter_tracker_t s_filter;
/** Latest inputs. Owner task only. */
static breath_inputs_t s_inputs;
/** Device-local calibration loaded before the first pass and changed only by the owner. */
static uint8_t s_element_gpio;
/** Latest view. Guarded by s_view_lock. */
static owner_view_t s_view;
/** Printer snapshot captured by the latest owner pass. Owner task only. */
static pd_printer_snapshot_t s_printer;
/** Relay status captured by the latest owner pass. Owner task only. */
static pd_relay_status_t s_relay;
/** Strap result, immutable after breath_control_start(). */
static breath_strap_report_t s_strap;

/** True while the owner runs. */
static atomic_bool s_ready;
/** OTA admission state, read by producers. */
static atomic_bool s_ota_active;
/** OTA state requested by the caller and applied by the owner. */
static atomic_bool s_ota_want;
/** OTA state that the owner applied. Owner task only. */
static bool s_ota_applied;
/** True while the owner is subscribed to the task watchdog. Owner task only. */
static bool s_watchdog_ok;
/** True while no output driver fault is latched. Owner task only. */
static bool s_driver_ok;
/** Time of the latest sample set. Owner task only. */
static uint64_t s_last_sample_us;
/** ISR sample bound written by the latest owner pass, 0 when none. Owner task only. */
static uint64_t s_sample_valid_until_us;
/** Hotspot state: true while the hotspot runs, refreshed once per second. Owner task only. */
static bool s_ap_on;
/** Operating state that the owner last handed to the saver, or restored at boot. Owner task only. */
static breath_state_record_t s_state_saved;
/** Uptime second of the latest hand-off to the saver. Owner task only. */
static uint64_t s_state_attempt_s;
/** Operating state that waits for the saver. Guarded by s_view_lock. */
static breath_state_record_t s_state_pending;
/** State saver task, or NULL when it could not start. Set once by breath_control_start(). */
static TaskHandle_t s_saver_task;

/** Appends one newest-first RAM entry when the owner fault sequence advanced. Owner task only. */
static void update_fault_history(uint64_t now_us)
{
    breath_fault_entry_t *entry; /* Newest fault entry. */
    uint32_t second;             /* Whole seconds of uptime. */

    if (s_owner.fault_seq == s_faults.sequence) {
        return;
    }
    second = (uint32_t)(now_us / 1000000u);
    (void)xSemaphoreTake(s_view_lock, portMAX_DELAY);
    memmove(&s_faults.entries[1], &s_faults.entries[0],
            sizeof(s_faults.entries[0]) * (BREATH_FAULT_HISTORY_MAX - 1u));
    entry = &s_faults.entries[0];
    memset(entry, 0, sizeof(*entry));
    entry->seq = s_owner.fault_seq;
    entry->code = s_owner.safety.fault;
    entry->boot_id = s_boot_id;
    entry->uptime_s = second;
    entry->mode = s_owner.selected;
    entry->target_c = s_owner.policy_out.target_c;
    entry->chamber_ok = s_owner.inputs.chamber.valid;
    entry->element_ok = s_owner.inputs.element.valid;
    entry->chamber_dc = entry->chamber_ok ? (int16_t)lround(s_owner.inputs.chamber.c * 10.0) : BREATH_DECI_INVALID;
    entry->element_dc = entry->element_ok ? (int16_t)lround(s_owner.inputs.element.c * 10.0) : BREATH_DECI_INVALID;
    entry->heater_on = s_owner.heater_cmd;
    entry->blower_on = s_owner.blower_cmd;
    s_faults.sequence = s_owner.fault_seq;
    s_faults.count = s_faults.count < BREATH_FAULT_HISTORY_MAX ? s_faults.count + 1u : BREATH_FAULT_HISTORY_MAX;
    (void)xSemaphoreGive(s_view_lock);
}

/**
 * Projects the latest owner data into the view and touches the state only when a client must see the change. Owner
 * task only.
 */
static void publish_view(uint64_t now_us)
{
    breath_snapshot_t native;             /* Native snapshot under construction. */
    breath_project_extra_t extra;         /* Values outside the owner state. */
    bool changed;                         /* The published snapshot differs. */

    update_fault_history(now_us);
    memset(&extra, 0, sizeof(extra));
    extra.filter_used_valid = s_filter.used_valid;
    extra.filter_used_s = s_filter.record.used_s;
    extra.filter_persist_ok = s_filter.persist_ok;
    extra.boot_id = s_boot_id;
    extra.seq = s_history.last_seq;
    extra.point = s_last_point;
    breath_owner_project(&s_owner, &extra, now_us, &native);
    (void)xSemaphoreTake(s_view_lock, portMAX_DELAY);
    changed = breath_snapshot_changed(&s_view.native, &native);
    s_view.ota_active = atomic_load(&s_ota_active);
    s_view.native = native;
    s_view.printer = s_printer;
    s_view.relay = s_relay;
    s_view.sequence++;
    (void)xSemaphoreGive(s_view_lock);
    if (changed) {
        pd_state_touch();
    }
}

/** Production output-kill paths of one driver failure, dispatched by breath_owner_driver_failoff_run(). */
static const breath_failoff_ops_t k_failoff_ops = {
    .heater_off = breath_outputs_heater_off_iram,
    .all_off = breath_outputs_failoff_iram,
};

/**
 * Applies one effect set. A driver failure latches a fault and locks the owner for this boot. A blower or unknown
 * failure drops every output; a heater or LED failure kills the heater only and keeps cooling (finding S4). Returns
 * false after a driver failure.
 */
static bool apply_effects(const breath_effects_t *effects, uint64_t now_us)
{
    esp_err_t err;                  /* Result of the output driver. */
    breath_output_fault_t failed = BREATH_OUTPUT_FAULT_NONE; /* First output group whose write failed. */

    err = breath_outputs_apply(effects, now_us, &failed);
    if (err == ESP_OK) {
        return true;
    }
    if (err == ESP_ERR_INVALID_STATE && effects->heater_on) {
        /* The final arm check refused the write: an OTA kill or an ISR-off record arrived after the pass. */
        bool ota = atomic_load(&s_ota_active); /* OTA kill or a late ISR record. */

        /* Heater-only kill: the blower stays on and the cooling deadline is kept (finding F5). */
        breath_outputs_heater_off_iram();
        breath_owner_arm_refused(&s_owner, ota, now_us);
        publish_view(now_us);
        return false;
    }
    ESP_LOGE(TAG, "output apply failed (%d): %s", (int)failed, esp_err_to_name(err));
    s_driver_ok = false;
    breath_owner_driver_failed(&s_owner, now_us);
    /* Only a failed blower write may leave the blower high; heater and LED failures keep cooling (finding S4). */
    (void)breath_owner_driver_failoff_run(failed, &k_failoff_ops);
    publish_view(now_us);
    return false;
}

/** Runs one routine filter checkpoint when the outputs are idle. Owner task only. */
static void filter_checkpoint(uint32_t second)
{
    esp_err_t err; /* Save outcome. */

    if (!breath_filter_checkpoint_due(&s_filter, s_owner.blower_cmd, s_owner.heater_cmd, s_owner.postrun_active,
                                      second)) {
        return;
    }
    err = breath_store_save_filter(&s_filter.record);
    breath_filter_checkpoint_done(&s_filter, err == ESP_OK);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "filter checkpoint not written: %s", esp_err_to_name(err));
    }
}

/**
 * Hands the operating state to the saver when breath_state_save_due() says so. The owner never waits for flash: the
 * saver writes the latest record, and a newer hand-off before the write replaces it. Owner task only.
 */
static void state_checkpoint(uint64_t now_us, uint32_t second)
{
    breath_state_record_t current; /* Operating state after this pass. */

    breath_owner_state_record(&s_owner, now_us, &current);
    if (s_saver_task == NULL ||
        !breath_state_save_due(&s_state_saved, &current, s_inputs.ota_active, second, s_state_attempt_s)) {
        return;
    }
    (void)xSemaphoreTake(s_view_lock, portMAX_DELAY);
    s_state_pending = current;
    (void)xSemaphoreGive(s_view_lock);
    s_state_saved = current;
    s_state_attempt_s = second;
    (void)xTaskNotifyGive(s_saver_task);
}

/** Writes the pending operating state after each hand-off. A failed write waits for the next hand-off. */
static void saver_task(void *argument)
{
    breath_state_record_t record; /* Copy of the pending record. */
    esp_err_t err;                /* Save outcome. */

    (void)argument;
    for (;;) {
        (void)ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        (void)xSemaphoreTake(s_view_lock, portMAX_DELAY);
        record = s_state_pending;
        (void)xSemaphoreGive(s_view_lock);
        err = breath_store_save_state(&record);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "operating state not saved: %s", esp_err_to_name(err));
        }
    }
}

/** Pushes one graph point, commits the due filter record, and hands off the due operating state. Owner task only. */
static void history_and_store(uint64_t now_us)
{
    uint32_t second = (uint32_t)(now_us / 1000000u); /* Whole seconds of uptime. */
    uint32_t elapsed;                                /* Whole seconds that the ring still has to cover. */
    breath_point_t point;                            /* New graph point. */
    pd_net_status_t net;                             /* Network status for the hotspot LED. */

    elapsed = breath_history_elapsed(&s_history, second);
    if (elapsed == 0u) {
        return;
    }
    memset(&point, 0, sizeof(point));
    point.s = second;
    point.c = s_owner.inputs.chamber.valid ? (int16_t)lround(s_owner.inputs.chamber.c * 10.0) : BREATH_DECI_INVALID;
    point.e = s_owner.inputs.element.valid ? (int16_t)lround(s_owner.inputs.element.c * 10.0) : BREATH_DECI_INVALID;
    point.t = s_owner.policy_out.target_c > 0 ? (int16_t)(s_owner.policy_out.target_c * 10) : BREATH_DECI_INVALID;
    point.f = (uint8_t)((s_owner.heater_cmd ? 1u : 0u) | (s_owner.blower_cmd ? 2u : 0u));
    (void)xSemaphoreTake(s_view_lock, portMAX_DELAY);
    breath_history_push(&s_history, &point);
    (void)xSemaphoreGive(s_view_lock);
    s_last_point = point;
    breath_filter_tracker_account(&s_filter, s_owner.blower_cmd, elapsed);
    filter_checkpoint(second);
    state_checkpoint(now_us, second);
    /* The hotspot state is a once-per-second input for the Dry LED. */
    pd_net_status(&net);
    s_ap_on = net.ap_on;
}

/** Builds the pressed-key mask of the four panel keys from the sampled button report. */
static uint8_t panel_pressed_mask(const breath_button_report_t *buttons)
{
    uint8_t mask = 0u; /* Pressed key bits. */
    unsigned i;        /* Button index. */

    for (i = 0; i < BREATH_BUTTON_COUNT; i++) {
        if (!buttons[i].active_low || buttons[i].level != 0) {
            continue;
        }
        switch (buttons[i].gpio) {
        case BREATH_PIN_BUTTON_AUTO:
            mask |= (uint8_t)(1u << BREATH_KEY_AUTO);
            break;
        case BREATH_PIN_BUTTON_ON:
            mask |= (uint8_t)(1u << BREATH_KEY_ON);
            break;
        case BREATH_PIN_BUTTON_DRY:
            mask |= (uint8_t)(1u << BREATH_KEY_DRY);
            break;
        case BREATH_PIN_BUTTON_POWER:
            mask |= (uint8_t)(1u << BREATH_KEY_POWER);
            break;
        default:
            break;
        }
    }
    return mask;
}

/** Samples both thermistors and runs one complete owner pass. Owner task only. */
static void sample_and_step(uint64_t now_us)
{
    breath_effects_t effects;       /* Requested changes of this pass. */
    breath_owner_inputs_t in;       /* Copied owner inputs. */
    breath_button_report_t buttons[BREATH_BUTTON_COUNT]; /* Panel key report. */
    pd_settings_t settings;         /* Copied settings. */
    uint64_t isr_off_us = 0u;       /* ISR-off time. */
    uint32_t isr_seq;               /* ISR-off sequence. */
    uint64_t previous_sample_valid; /* Sample bound that the consumed ISR record observed. */
    uint64_t sample_valid_until;    /* New ISR sample bound. */

    breath_inputs_sample(now_us, &s_inputs);
    s_inputs.deadline_ready = breath_outputs_deadline_ready();
    s_inputs.watchdog_ready = s_watchdog_ok;
    s_inputs.driver_ok = s_driver_ok;
    s_inputs.ota_active = atomic_load(&s_ota_active);
    s_inputs.kill_generation = breath_outputs_kill_generation();
    isr_seq = breath_outputs_consume_heater_forced_off(&isr_off_us);
    s_inputs.heater_forced_off_seq = isr_seq;
    s_inputs.heater_forced_off_us = isr_off_us;
    previous_sample_valid = s_sample_valid_until_us;
    s_last_sample_us = now_us;

    breath_inputs_buttons(buttons);
    memset(&in, 0, sizeof(in));
    pd_settings_get(&settings);
    in.settings = settings.heater;
    pd_printer_get(&s_printer);
    pd_relay_status(&s_relay);
    breath_printer_view_update(&in.printer, &s_printer, &s_relay, (int64_t)now_us);
    in.element_gpio = s_element_gpio;
    breath_sensor_views(s_inputs.ntc, in.element_gpio, &settings.heater, now_us, &in.element, &in.chamber);
    in.deadline_ready = s_inputs.deadline_ready;
    in.watchdog_ready = s_inputs.watchdog_ready;
    in.driver_ok = s_inputs.driver_ok;
    in.strap_ok = s_strap.inferred_reference_ohm != 0u;
    in.ota_active = s_inputs.ota_active;
    in.panel_pressed_mask = panel_pressed_mask(buttons);
    in.ap_blink = s_ap_on;
    in.kill_generation = s_inputs.kill_generation;
    in.isr_off_seq = isr_seq;
    in.isr_off_us = isr_off_us;
    in.sample_valid_until_us = previous_sample_valid;
    breath_owner_step(&s_owner, &in, now_us, &effects);
    /* The ISR bound follows the same admission that the owner used for the lease and the heater. */
    sample_valid_until = s_owner.safety_out.heat_allowed ? now_us + BREATH_SAMPLE_STALE_US : 0u;
    breath_outputs_set_sample_valid(sample_valid_until);
    s_sample_valid_until_us = sample_valid_until;
    (void)apply_effects(&effects, now_us);
    if (effects.hotspot_request) {
        pd_net_force_ap();
    }
    history_and_store(now_us);
    publish_view(now_us);
}

/** Saves one filter record through the synchronous NVS adapter for breath_filter_reset(). ctx is unused. */
static bool save_filter_record(const breath_filter_record_t *record, void *ctx)
{
    (void)ctx;
    return breath_store_save_filter(record) == ESP_OK;
}

/** Commits a new filter baseline. Owner task only; a change carries it alone. */
static breath_result_t execute_filter_reset(uint64_t now_us)
{
    if (breath_filter_reset(&s_filter, s_owner.blower_cmd, s_owner.heater_cmd, s_owner.postrun_active,
                            now_us / 1000000u, save_filter_record, NULL) != BREATH_FILTER_RESET_OK) {
        return breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_OWNER_UNAVAILABLE);
    }
    return breath_result_make(BREATH_STATUS_OK, BREATH_REASON_COMPLETED);
}

/**
 * Executes one whole change: validate the patch on a copy, check every runtime action on the scratch owner state,
 * then commit the settings in RAM, then commit the scratch owner state. A refusal at any step applies nothing.
 * Owner task only.
 */
/**
 * Typed mutation of one change for pd_settings_try_update(). ctx is the breath_change_t. It returns false with
 * err set when the heater codec refuses the change, so nothing is committed.
 */
static bool change_mutate(pd_settings_t *cand, void *ctx, char *err, size_t err_len)
{
    return breath_change_apply_settings((const breath_change_t *)ctx, &cand->heater, err, err_len);
}

static breath_result_t execute_change(const breath_change_t *change, uint64_t now_us)
{
    breath_result_t result = breath_result_make(BREATH_STATUS_OK, BREATH_REASON_COMPLETED); /* Result. */
    breath_request_t requests[3];  /* Runtime actions of this change. */
    size_t request_count = 0;      /* Runtime actions built. */
    breath_snapshot_t *current = &s_change_current; /* Owner state that breath_change_requests reads. */
    pd_settings_t *cand = &s_change_settings;       /* Candidate settings: current record plus the typed change. */
    char err[96] = "";             /* Codec refusal text of this pass; the caller already reported it. */
    bool has_settings;             /* The change holds a settings member. */

    has_settings = breath_change_has_settings(change);
    pd_settings_get(cand);
    if (has_settings && !breath_change_apply_settings(change, &cand->heater, err, sizeof(err))) {
        return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
    }
    memset(current, 0, sizeof(*current));
    current->enabled = s_owner.enabled;
    if (!breath_change_requests(change, current, requests, &request_count, err, sizeof(err))) {
        return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
    }
    if (change->have_element_gpio) {
        if (!breath_owner_can_map(&s_owner) || atomic_load(&s_ota_want)) {
            return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_MAP_BUSY);
        }
        esp_err_t err_save = breath_store_save_element_gpio((uint8_t)change->element_gpio); /**< Durable before use. */
        if (err_save != ESP_OK) {
            ESP_LOGE(TAG, "element pin not saved: %s", esp_err_to_name(err_save));
            return breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_MAP_SAVE);
        }
        s_element_gpio = (uint8_t)change->element_gpio;
        return result;
    }
    /* breath_change_requests admits a filter reset only alone: it is a filter baseline, not a runtime action. */
    if (request_count == 1u && requests[0].cmd == BREATH_CMD_FILTER_RESET) {
        return execute_filter_reset(now_us);
    }
    if (request_count > 0u) {
        result = breath_owner_batch_check(&s_owner, &s_scratch, requests, request_count, &cand->heater, now_us);
        if (result.status >= BREATH_STATUS_BAD_REQUEST) {
            return result;
        }
    }
    if (has_settings) {
        uint32_t mask = 0;        /* Changed groups. */
        esp_err_t applied;        /* Settings commit result. */

        /* RAM only, no lock wait: a settings save in progress must not block this task or lapse the heater lease. */
        applied = pd_settings_try_update(change_mutate, (void *)change, &mask);
        if (applied != ESP_OK) {
            if (applied == ESP_ERR_TIMEOUT || applied == ESP_ERR_NO_MEM) {
                /* A busy store or a short heap: the change is valid, so the caller may retry. */
                return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_SETTINGS_BUSY);
            }
            return applied == ESP_ERR_INVALID_STATE
                       ? breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_LOCKED)
                       : breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
        }
    }
    if (request_count > 0u) {
        s_owner = s_scratch;
    } else if (has_settings) {
        /* A settings-only change: the next published view derives Dry and filter values from the new record. */
        s_owner.inputs.settings = cand->heater;
    }
    return result;
}

/** Executes one native request and completes its slot. */
static void execute_request(const breath_queue_item_t *item, uint64_t now_us)
{
    breath_result_t result; /* Result of the request. */

    switch (item->request.cmd) {
    case BREATH_CMD_CHANGE:
        result = execute_change(&item->request.change, now_us);
        break;
    default:
        result = breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
        break;
    }
    /* Refresh both roles and safety after flash, before completing or taking the next queued action. */
    if (item->request.change.have_element_gpio && result.status == BREATH_STATUS_OK) {
        sample_and_step((uint64_t)esp_timer_get_time());
    } else {
        publish_view(now_us);
    }
    (void)xSemaphoreTake(s_hub_lock, portMAX_DELAY);
    breath_hub_finish(&s_hub, item, result);
    (void)xSemaphoreGive(s_hub_lock);
    if (item->slot < BREATH_SLOT_COUNT && s_slot_done[item->slot] != NULL) {
        (void)xSemaphoreGive(s_slot_done[item->slot]);
    }
}

/** Applies one OTA transition and acknowledges it. Owner task only. */
static void apply_ota(bool active, uint64_t now_us)
{
    breath_effects_t effects; /* Requested changes. */

    memset(&effects, 0, sizeof(effects));
    atomic_store(&s_ota_active, active);
    /* An OTA start already bumped the kill generation in breath_control_ota(); the next owner pass applies the
     * closed admission through the safety step. The active session is cancelled here, so a failed upload cannot
     * resume forced heat (finding F11). No test is restored when the upload stops. */
    if (active) {
        breath_owner_ota_cancel(&s_owner, now_us);
    }
    (void)effects;
    (void)xSemaphoreTake(s_hub_lock, portMAX_DELAY);
    breath_hub_set_kill_generation(&s_hub, breath_outputs_kill_generation());
    (void)xSemaphoreGive(s_hub_lock);
    s_ota_applied = active;
    publish_view(now_us);
    (void)xSemaphoreGive(s_ack);
}

/** Records the boot strap test and first uncorrected estimates without sampling the hardware again. */
static void log_boot_sensors(void)
{
    static const char *const classes[] = { /**< Names for the GPIO19 test results. */
        [BREATH_STRAP_LOW] = "low", [BREATH_STRAP_HIGH] = "high",
        [BREATH_STRAP_FLOATING] = "floating", [BREATH_STRAP_UNSTABLE] = "unstable",
    };
    if (s_strap.error[0]) {
        pd_log_event(PD_LOG_WARN, "GPIO19 strap setup failed: %s", s_strap.error);
    } else {
        const uint8_t *up = s_strap.pull_up_levels;     /**< Boot samples with the pull-up. */
        const uint8_t *down = s_strap.pull_down_levels; /**< Boot samples with the pull-down. */
        _Static_assert(BREATH_STRAP_SAMPLES == 3, "Log each strap sample");
        pd_log_event(PD_LOG_INFO, "GPIO19 strap: %s (pull-up %d%d%d, pull-down %d%d%d)", classes[s_strap.classification],
                     up[0], up[1], up[2], down[0], down[1], down[2]);
    }
    unsigned i; /**< Index of the first sample from each thermistor. */
    for (i = 0; i < BREATH_ADC_CHANNEL_COUNT; i++) {
        const breath_ntc_sample_t *ntc = &s_inputs.ntc[i]; /**< Estimates before user offsets. */
        const char *name = s_element_gpio > 1u ? "Unknown" : i == s_element_gpio ? "Heater" : "Chamber"; /**< Applied role. */
        if (ntc->temperature_33000_ok && ntc->temperature_82000_ok) {
            pd_log_event(PD_LOG_INFO, "%s sensor GPIO%u: %lu mV (33 kOhm %.1f C, 82 kOhm %.1f C)", name, i,
                         (unsigned long)ntc->mv, ntc->temperature_33000_c, ntc->temperature_82000_c);
        } else {
            pd_log_event(PD_LOG_WARN, "%s sensor GPIO%u: temperature estimates unavailable", name, i);
        }
    }
}

/** Owner task: watchdog subscription, first pass, and the sample and request loop. */
static void owner_task(void *argument)
{
    (void)argument;
    uint64_t now; /* Current time. */

    s_driver_ok = true;
    if (esp_task_wdt_add(NULL) == ESP_OK) {
        s_watchdog_ok = true;
    } else {
        s_watchdog_ok = false;
        ESP_LOGE(TAG, "task watchdog subscription failed: heater admission disabled");
    }
    s_inputs.watchdog_ready = s_watchdog_ok;
    now = (uint64_t)esp_timer_get_time();
    sample_and_step(now);
    log_boot_sensors();
    atomic_store(&s_ready, true);
    (void)xSemaphoreGive(s_ack);
    for (;;) {
        bool want;             /* Requested OTA state. */
        unsigned executed = 0; /* Requests executed in this pass. */

        now = (uint64_t)esp_timer_get_time();
        want = atomic_load(&s_ota_want);
        if (want != s_ota_applied) {
            apply_ota(want, now);
        }
        while (executed < REQUESTS_PER_PASS) {
            breath_queue_item_t item; /* Queued request. */
            bool have;                /* A request was taken. */

            /* Fresh time for each request: a slow request earlier in this pass must not stretch the admission
             * window of the next one, or a request whose waiter timed out could still start. */
            now = (uint64_t)esp_timer_get_time();
            (void)xSemaphoreTake(s_hub_lock, portMAX_DELAY);
            have = breath_hub_next(&s_hub, now, &item);
            (void)xSemaphoreGive(s_hub_lock);
            if (!have) {
                break;
            }
            execute_request(&item, now);
            executed++;
        }
        now = (uint64_t)esp_timer_get_time();
        if (now >= s_last_sample_us + (uint64_t)BREATH_ADC_SAMPLE_PERIOD_MS * 1000u) {
            sample_and_step(now);
        }
        if (s_watchdog_ok && esp_task_wdt_reset() != ESP_OK) {
            s_watchdog_ok = false;
            s_inputs.watchdog_ready = false;
            ESP_LOGE(TAG, "task watchdog reset failed: heater admission disabled");
        }
        now = (uint64_t)esp_timer_get_time();
        {
            uint64_t due = s_last_sample_us + (uint64_t)BREATH_ADC_SAMPLE_PERIOD_MS * 1000u; /* Next sample. */
            uint32_t wait_ms = 1u; /* Owner wait. */

            if (due > now) {
                wait_ms = (uint32_t)((due - now + 999u) / 1000u);
            }
            if (wait_ms > BREATH_ADC_SAMPLE_PERIOD_MS) {
                wait_ms = BREATH_ADC_SAMPLE_PERIOD_MS;
            }
            TickType_t ticks = pdMS_TO_TICKS(wait_ms); /**< Owner wait in ticks, at least one. */

            if (ticks == 0) {
                /* 100 Hz tick: 1 to 9 ms truncates to 0 and the priority-5 owner spins. */
                ticks = 1;
            }
            (void)xSemaphoreTake(s_wake, ticks);
        }
    }
}

esp_err_t breath_control_start(void)
{
    esp_err_t input_error; /* Result of the input adapter. */

    if (atomic_load(&s_ready)) {
        return ESP_OK;
    }
    if (s_task != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_hub_lock == NULL) {
        s_hub_lock = xSemaphoreCreateMutex();
    }
    if (s_view_lock == NULL) {
        s_view_lock = xSemaphoreCreateMutex();
    }
    if (s_wake == NULL) {
        s_wake = xSemaphoreCreateBinary();
    }
    if (s_ack == NULL) {
        s_ack = xSemaphoreCreateBinary();
    }
    for (unsigned i = 0; i < BREATH_SLOT_COUNT; i++) {
        if (s_slot_done[i] == NULL) {
            s_slot_done[i] = xSemaphoreCreateBinary();
        }
    }
    if (s_hub_lock == NULL || s_view_lock == NULL || s_wake == NULL || s_ack == NULL) {
        ESP_LOGE(TAG, "cannot create the owner synchronization objects");
        return ESP_ERR_NO_MEM;
    }
    for (unsigned i = 0; i < BREATH_SLOT_COUNT; i++) {
        if (s_slot_done[i] == NULL) {
            ESP_LOGE(TAG, "cannot create the owner synchronization objects");
            return ESP_ERR_NO_MEM;
        }
    }
    input_error = breath_inputs_init();
    if (input_error != ESP_OK) {
        ESP_LOGE(TAG, "input setup failed: %s", esp_err_to_name(input_error));
    }
    breath_inputs_strap(&s_strap);
    {
        breath_filter_record_t record; /* Loaded filter record. */
        breath_filter_load_t status;   /* Mapped load outcome. */
        esp_err_t store_error;         /* Result of the synchronous load. */
        uint64_t now = (uint64_t)esp_timer_get_time(); /* Boot time. */

        s_boot_id = esp_random() | 1u; /* Random per boot and never zero. */
        s_element_gpio = breath_store_element_gpio();
        breath_owner_init(&s_owner, now);
        breath_history_init(&s_history);
        breath_history_set_boot_id(&s_history, s_boot_id);
        memset(&record, 0, sizeof(record));
        store_error = breath_store_load_filter(&record);
        if (store_error == ESP_OK) {
            status = BREATH_FILTER_LOAD_OK;
        } else if (store_error == ESP_ERR_NVS_NOT_FOUND) {
            status = BREATH_FILTER_LOAD_MISSING;
        } else {
            status = BREATH_FILTER_LOAD_UNREADABLE;
            ESP_LOGW(TAG, "filter usage unknown: %s", esp_err_to_name(store_error));
        }
        breath_filter_tracker_init(&s_filter, status, &record);
        {
            breath_state_record_t saved; /* Operating state of the previous boot. */

            store_error = breath_store_load_state(&saved);
            if (store_error == ESP_OK) {
                breath_owner_restore(&s_owner, &saved, now);
            } else if (store_error != ESP_ERR_NVS_NOT_FOUND) {
                ESP_LOGW(TAG, "saved operating state not readable, starting in Auto: %s", esp_err_to_name(store_error));
            }
            breath_owner_state_record(&s_owner, now, &s_state_saved);
            s_state_attempt_s = now / 1000000u;
        }
        /* Faults are RAM only: the history of this boot starts empty and no latch key is read or written. */
        memset(&s_faults, 0, sizeof(s_faults));
        s_faults.version = BREATH_RECORD_VERSION;
    }
    breath_hub_init(&s_hub);
    breath_hub_set_kill_generation(&s_hub, breath_outputs_kill_generation());
    if (xTaskCreate(saver_task, "breath_save", SAVER_STACK, NULL, SAVER_PRIORITY, &s_saver_task) != pdPASS) {
        /* The heater still runs; only the restart keeps no new state. */
        ESP_LOGE(TAG, "cannot create the state saver task: state changes are not saved");
        s_saver_task = NULL;
    }
    if (xTaskCreate(owner_task, "breath_ctl", OWNER_STACK, NULL, OWNER_PRIORITY, &s_task) != pdPASS) {
        ESP_LOGE(TAG, "cannot create the output owner task");
        s_task = NULL;
        return ESP_ERR_NO_MEM;
    }
    if (xSemaphoreTake(s_ack, pdMS_TO_TICKS(START_WAIT_MS)) != pdTRUE) {
        ESP_LOGE(TAG, "output owner did not start in time");
        return ESP_ERR_TIMEOUT;
    }
    return atomic_load(&s_ready) ? ESP_OK : ESP_FAIL;
}

breath_result_t breath_control_request(const breath_request_t *request)
{
    uint16_t slot;             /* Reserved completion slot. */
    uint32_t generation;       /* Slot generation at reservation. */
    breath_result_t rejected;  /* Rejection of a full queue. */
    uint64_t queued_us;        /* Admission time. */

    if (request == NULL) {
        return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
    }
    if (!atomic_load(&s_ready)) {
        return breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_OWNER_UNAVAILABLE);
    }
    if (atomic_load(&s_ota_active)) {
        return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_OTA);
    }
    (void)xSemaphoreTake(s_hub_lock, portMAX_DELAY);
    if (atomic_load(&s_ota_active)) {
        (void)xSemaphoreGive(s_hub_lock);
        return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_OTA);
    }
    if (!breath_hub_reserve(&s_hub, &slot, &generation)) {
        (void)xSemaphoreGive(s_hub_lock);
        return breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_QUEUE_FULL);
    }
    /* Drop a stale completion of an earlier use of this slot. */
    while (xSemaphoreTake(s_slot_done[slot], 0) == pdTRUE) {
        /* Drop a stale completion. */
    }
    queued_us = (uint64_t)esp_timer_get_time();
    if (!breath_hub_submit(&s_hub, request, queued_us, slot, generation, &rejected)) {
        breath_hub_release(&s_hub, slot, generation);
        (void)xSemaphoreGive(s_hub_lock);
        return rejected;
    }
    (void)xSemaphoreGive(s_hub_lock);
    (void)xSemaphoreGive(s_wake);
    for (;;) {
        breath_result_t result; /* Completed result. */
        breath_wait_t wait;     /* Waiter poll outcome. */
        uint64_t now = (uint64_t)esp_timer_get_time(); /* Poll time. */

        (void)xSemaphoreTake(s_hub_lock, portMAX_DELAY);
        wait = breath_hub_wait(&s_hub, slot, generation, queued_us, now, &result);
        (void)xSemaphoreGive(s_hub_lock);
        if (wait != BREATH_WAIT_PENDING) {
            return result;
        }
        /* No second expiry here: breath_hub_wait owns the queued timeout, and an executing slot stays pending
         * until the owner completes it. One tick is the fallback for a request that the owner rejects without a
         * completion signal. */
        (void)xSemaphoreTake(s_slot_done[slot], 1);
    }
}

void breath_control_ota(bool active)
{
    if (!atomic_load(&s_ready)) {
        if (active) {
            breath_outputs_bump_kill();
            breath_outputs_failoff_iram();
        }
        return;
    }
    /* Drop a stale acknowledgement before the request can produce a new one. */
    while (xSemaphoreTake(s_ack, 0) == pdTRUE) {
        /* Drop a stale acknowledgement. */
    }
    atomic_store(&s_ota_active, active);
    atomic_store(&s_ota_want, active);
    if (active) {
        /* Close the heater and the LEDs before the bounded acknowledgement wait. */
        breath_outputs_bump_kill();
        (void)xSemaphoreTake(s_hub_lock, portMAX_DELAY);
        breath_hub_set_kill_generation(&s_hub, breath_outputs_kill_generation());
        (void)xSemaphoreGive(s_hub_lock);
    }
    (void)xSemaphoreGive(s_wake);
    if (xSemaphoreTake(s_ack, pdMS_TO_TICKS(BREATH_OTA_ACK_WAIT_US / 1000u)) != pdTRUE) {
        if (active) {
            ESP_LOGE(TAG, "owner did not acknowledge the OTA stop: forcing outputs off");
            breath_outputs_failoff_iram();
        } else {
            ESP_LOGE(TAG, "owner did not acknowledge the OTA end");
        }
    }
}

breath_result_t breath_control_change(const breath_change_t *change, bool persist, char *err, size_t err_len)
{
    breath_snapshot_t snapshot;     /* Applied state for the enabled default. */
    breath_request_t built[3];      /* Owner requests, built only to validate the combination. */
    size_t built_count = 0;         /* Requests built. */
    breath_request_t request;       /* The one change request. */
    breath_result_t result;         /* Result of the owner. */
    bool has_settings;              /* The change holds a settings member. */

    if (change == NULL) {
        if (err != NULL && err_len > 0) {
            snprintf(err, err_len, "%s", "missing change");
        }
        return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
    }
    breath_control_snapshot(&snapshot);
    if (!breath_change_requests(change, &snapshot, built, &built_count, err, err_len)) {
        return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
    }
    has_settings = breath_change_has_settings(change);
    if (has_settings) {
        pd_settings_t record;        /* Current settings record. */
        breath_settings_t cand;      /* Candidate heater settings, used only for the typed range check. */

        /* Range-check the change locally so a bad value returns its text here. The owner checks it again. */
        pd_settings_get(&record);
        cand = record.heater;
        if (!breath_change_apply_settings(change, &cand, err, err_len)) {
            return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
        }
    }
    request = (breath_request_t){0};
    request.cmd = BREATH_CMD_CHANGE;
    request.change = *change;
    result = breath_control_request(&request);
    if (result.status >= BREATH_STATUS_BAD_REQUEST) {
        return result;
    }
    if (persist && has_settings && pd_settings_flush() != ESP_OK) {
        if (err != NULL && err_len > 0) {
            snprintf(err, err_len, "%s", "settings applied but not saved to flash");
        }
        return breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_NONE);
    }
    pd_activity();
    return result;
}

bool breath_control_ready(void)
{
    return atomic_load(&s_ready);
}

void breath_control_snapshot(breath_snapshot_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (s_view_lock == NULL) {
        return;
    }
    (void)xSemaphoreTake(s_view_lock, portMAX_DELAY);
    *out = s_view.native;
    (void)xSemaphoreGive(s_view_lock);
}

void breath_control_capture(breath_snapshot_t *snapshot, pd_printer_snapshot_t *printer, pd_relay_status_t *relay)
{
    if (snapshot == NULL || printer == NULL || relay == NULL) {
        return;
    }
    memset(snapshot, 0, sizeof(*snapshot));
    memset(printer, 0, sizeof(*printer));
    memset(relay, 0, sizeof(*relay));
    if (s_view_lock == NULL) {
        return;
    }
    (void)xSemaphoreTake(s_view_lock, portMAX_DELAY);
    *snapshot = s_view.native;
    *printer = s_view.printer;
    *relay = s_view.relay;
    (void)xSemaphoreGive(s_view_lock);
}

uint32_t breath_control_history_page(uint32_t after, uint32_t limit, breath_history_page_t *page)
{
    uint32_t copied; /* Points in the page. */

    if (page == NULL) {
        return 0u;
    }
    memset(page, 0, sizeof(*page));
    if (s_view_lock == NULL) {
        return 0u;
    }
    (void)xSemaphoreTake(s_view_lock, portMAX_DELAY);
    copied = breath_history_get(&s_history, after, limit, page);
    (void)xSemaphoreGive(s_view_lock);
    return copied;
}

bool breath_control_faults(breath_faults_record_t *out)
{
    if (out == NULL) {
        return false;
    }
    if (!atomic_load(&s_ready)) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (s_view_lock == NULL) {
        return false;
    }
    (void)xSemaphoreTake(s_view_lock, portMAX_DELAY);
    *out = s_faults;
    (void)xSemaphoreGive(s_view_lock);
    return true;
}

const char *breath_result_text(breath_result_t result)
{
    switch (result.reason) {
    case BREATH_REASON_COMPLETED:
    case BREATH_REASON_ALREADY_OFF:
    case BREATH_REASON_NONE:
        return "";
    case BREATH_REASON_LOCKED:
        return "heating is locked after a fault";
    case BREATH_REASON_SENSOR:
        return "a thermistor fault inhibits heating";
    case BREATH_REASON_OTA:
        return "output tests are closed during an update";
    case BREATH_REASON_BAD_ARGUMENT:
        return "the command arguments are not valid";
    case BREATH_REASON_QUEUE_FULL:
        return "the output owner is busy";
    case BREATH_REASON_EXPIRED:
        return "the request expired before the output owner ran it";
    case BREATH_REASON_OWNER_UNAVAILABLE:
        return "the output owner is not available";
    case BREATH_REASON_DEADLINE_UNAVAILABLE:
        return "the output deadline timer is not available";
    case BREATH_REASON_WATCHDOG_UNAVAILABLE:
        return "the output owner watchdog is not available";
    case BREATH_REASON_DRIVER_FAULT:
        return "an output driver reported a fault";
    case BREATH_REASON_MAP_BUSY:
        return "Sensor mapping blocked while active. Turn off the heater and wait for the blower to stop.";
    case BREATH_REASON_MAP_SAVE:
        return "Could not save sensor mapping to flash. Try again.";
    case BREATH_REASON_SETTINGS_BUSY:
        return "settings are being saved; send the change again";
    case BREATH_REASON_NOT_DRY:
        return "drying requires Dry mode switched on; select Dry first";
    default:
        return "the request failed";
    }
}
