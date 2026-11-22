/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Breath output owner. The task owns the pure state machine, the request queue, the completion slots, the
 * 20 ms sample loop, the snapshot view, and the task-watchdog subscription. It applies effects GPIO first and
 * publishes only after the GPIO calls. The OTA hook bumps the kill generation and drives the heater and LEDs low
 * before it waits for the owner.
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
#include "breath_settings.h"
#include "breath_outputs.h"
#include "breath_printer.h"
#include "breath_store.h"
#include "breath_history.h"

/** Log tag of the owner. */
static const char *TAG = "breath_ctl";
/**
 * Owner task stack in bytes: the state machine, one snapshot build, one log line, and one settings commit of a change.
 * The settings apply (pd_settings_try_apply_json) holds a 640-byte candidate record and a cJSON parse on this stack,
 * so 4096 left too little margin; the large locals of execute_change are file-scope statics.
 */
#define OWNER_STACK 6144
/** Owner task priority. */
#define OWNER_PRIORITY 5
/** Longest wait for the first owner pass in milliseconds. */
#define START_WAIT_MS 1000
/** Poll interval of the API waiter in milliseconds. */
#define WAIT_POLL_MS 2
/** Largest number of queued requests that the owner executes in one pass. */
#define REQUESTS_PER_PASS 4

/** Snapshot of the owner data that the HTTP task copies. */
typedef struct {
    uint32_t sequence;                              /**< Publication sequence. */
    bool ota_active;                                /**< OTA admission state. */
    breath_snapshot_t native;                       /**< Applied native snapshot. */
    breath_history_t history;                       /**< Graph ring, owner-written. */
    breath_faults_record_t faults;                  /**< Fault list of this boot. */
} owner_view_t;

/** Lock of the request queue and the completion slots. */
static SemaphoreHandle_t s_hub_lock;
/** Lock of the published view. */
static SemaphoreHandle_t s_view_lock;
/** Binary semaphore that wakes the owner for a request or an OTA change. */
static SemaphoreHandle_t s_wake;
/** Binary semaphore that the owner gives after the first pass and after each OTA change. */
static SemaphoreHandle_t s_ack;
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
/** Graph ring. Owner task only. */
static breath_history_t s_history;
/** Fault list of this boot. Owner task only. */
static breath_faults_record_t s_faults;
/** Boot identifier. */
static uint32_t s_boot_id;
/** Latest graph point sequence. Owner task only. */
static uint32_t s_history_seq;
/** Latest graph point, copied into the live native snapshot. Owner task only. */
static breath_point_t s_last_point;
/** Filter usage and checkpoint state. Owner task only. */
static breath_filter_tracker_t s_filter;
/** Latest inputs. Owner task only. */
static breath_inputs_t s_inputs;
/** Latest view. Guarded by s_view_lock. */
static owner_view_t s_view;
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

/** Converts one converted NTC sample into the pure sensor view. */
static breath_sensor_view_t sensor_from_ntc(const breath_ntc_sample_t *ntc, uint64_t now_us)
{
    breath_sensor_view_t v; /* View under construction. */
    uint64_t age_us;        /* Sample age. */

    memset(&v, 0, sizeof(v));
    if (ntc == NULL) {
        return v;
    }
    age_us = now_us > ntc->sample_us ? now_us - ntc->sample_us : 0u;
    v.valid = ntc->conservative_ok && ntc->fault == BREATH_NTC_FAULT_NONE && !ntc->stale &&
              age_us < BREATH_SAMPLE_STALE_US;
    v.raw_valid = ntc->raw_valid;
    v.calibrated_valid = ntc->conservative_ok;
    v.raw_c = ntc->conservative_temperature_c;
    v.c = ntc->conservative_temperature_c;
    v.guard_c = ntc->conservative_temperature_c;
    v.age_ms = (uint32_t)(age_us / 1000u);
    v.fault = ntc->fault;
    v.table_range = ntc->table_range;
    return v;
}

/** Copies the owner result into the applied native snapshot. */
static void build_native(breath_snapshot_t *out, uint64_t now_us)
{
    uint8_t i; /* LED index. */

    memset(out, 0, sizeof(*out));
    out->mode = s_owner.selected == BREATH_MODE_OFF || !s_owner.enabled ? BREATH_MODE_OFF : s_owner.selected;
    out->selected = s_owner.selected;
    out->enabled = s_owner.enabled;
    out->op = s_owner.op;
    out->reason = s_owner.reason;
    out->have_inhibit = s_owner.safety_out.inhibit;
    out->inhibit = s_owner.safety_out.inhibit_code;
    out->target.valid = s_owner.policy_out.target_c > 0;
    out->target.eff_c = s_owner.policy_out.target_c;
    out->target.src = s_owner.policy_out.src;
    out->target.class_valid = s_owner.policy_out.cls_valid;
    out->target.class_c = s_owner.policy_out.cls_target_c;
    out->chamber = s_owner.inputs.chamber;
    out->element = s_owner.inputs.element;
    out->heater_on = s_owner.heater_cmd;
    out->blower_on = s_owner.blower_cmd;
    out->dry.target_c = s_owner.policy_out.target_c;
    out->dry.running = s_owner.policy.dry_running;
    if (s_owner.policy.dry_running && s_owner.policy.dry_end_us > now_us) {
        out->dry.have_left = true;
        out->dry.left_s = (uint32_t)((s_owner.policy.dry_end_us - now_us) / 1000000u);
    }
    snprintf(out->material.name, sizeof(out->material.name), "%s", s_owner.inputs.printer.material);
    out->material.cls = s_owner.policy_out.cls_valid ? s_owner.policy_out.cls : BREATH_CLASS_OTHER;
    out->material.heat = s_owner.policy_out.cls_valid &&
                         s_owner.inputs.settings.classes[s_owner.policy_out.cls].heat;
    out->material.cls_target_c = s_owner.policy_out.cls_target_c;
    out->material.meta = s_owner.inputs.printer.meta;
    out->material.job_lock = s_owner.policy.job_lock;
    out->material.job_count = s_owner.policy.job_class_count;
    memcpy(out->material.job, s_owner.policy.job_classes, sizeof(out->material.job));
    out->filter.used_valid = s_filter.used_valid;
    out->filter.used_h = (float)((double)s_filter.record.used_s / 3600.0);
    out->filter.left_valid = s_filter.used_valid;
    /* The remaining time and the due flag are derived runtime values; the configured life stays in the settings. */
    float filter_life_h = (float)s_owner.inputs.settings.filter_life_h;
    out->filter.left_h = filter_life_h > out->filter.used_h ? filter_life_h - out->filter.used_h : 0.0f;
    out->filter.due = out->filter.used_valid && out->filter.used_h >= filter_life_h;
    out->filter.persist_ok = s_filter.persist_ok;
    out->fault.latched = s_owner.safety.latched;
    out->fault.code = s_owner.safety.fault;
    out->fault.have_seq = s_owner.fault_seq != 0u;
    out->fault.seq = s_owner.fault_seq;
    out->relay_rev_valid = s_owner.inputs.printer.relay_rev_valid;
    out->relay_rev = s_owner.inputs.printer.relay_rev;
    for (i = 0; i < BREATH_LED_COUNT_MASK; i++) {
        if ((s_owner.led_blink_mask & (1u << i)) != 0u) {
            out->leds[i] = i == 3 ? BREATH_LED_BLINK2 : BREATH_LED_BLINK1;
        } else if ((s_owner.led_mask & (1u << i)) != 0u) {
            out->leds[i] = BREATH_LED_ON;
        } else {
            out->leds[i] = BREATH_LED_OFF;
        }
    }
    out->boot_id = s_boot_id;
    out->point = s_last_point;
    out->seq = s_last_point.s != 0u ? s_last_point.s : s_history_seq;
}

/** Appends one newest-first RAM entry when the owner fault sequence advanced. Owner task only. */
static void update_fault_history(uint64_t now_us)
{
    breath_fault_entry_t *entry; /* Newest fault entry. */
    uint32_t second;             /* Whole seconds of uptime. */

    if (s_owner.fault_seq == s_faults.sequence) {
        return;
    }
    second = (uint32_t)(now_us / 1000000u);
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
}

/** Copies the latest owner data into the view. Owner task only. */
static void publish_view(uint64_t now_us)
{
    breath_snapshot_t native;         /* Native snapshot under construction. */

    update_fault_history(now_us);
    build_native(&native, now_us);
    (void)xSemaphoreTake(s_view_lock, portMAX_DELAY);
    s_view.ota_active = atomic_load(&s_ota_active);
    s_view.native = native;
    s_view.history = s_history;
    s_view.faults = s_faults;
    s_view.sequence++;
    (void)xSemaphoreGive(s_view_lock);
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
        if (effects->publish) {
            pd_state_touch();
        }
        return true;
    }
    if (err == ESP_ERR_INVALID_STATE && effects->heater_on) {
        /* The final arm check refused the write: an OTA kill or an ISR-off record arrived after the pass. */
        bool ota = atomic_load(&s_ota_active); /* OTA kill or a late ISR record. */

        /* Heater-only kill: the blower stays on and the cooling deadline is kept (finding F5). */
        breath_outputs_heater_off_iram();
        breath_owner_arm_refused(&s_owner, ota, now_us);
        publish_view(now_us);
        pd_state_touch();
        return false;
    }
    ESP_LOGE(TAG, "output apply failed (%d): %s", (int)failed, esp_err_to_name(err));
    s_driver_ok = false;
    breath_owner_driver_failed(&s_owner, now_us);
    /* Only a failed blower write may leave the blower high; heater and LED failures keep cooling (finding S4). */
    (void)breath_owner_driver_failoff_run(failed, &k_failoff_ops);
    publish_view(now_us);
    pd_state_touch();
    return false;
}

/** Runs one routine filter checkpoint when the owner is disabled and idle. Owner task only. */
static void filter_checkpoint(uint32_t second)
{
    esp_err_t err; /* Save outcome. */

    if (!breath_filter_checkpoint_due(&s_filter, s_owner.enabled, s_owner.heater_cmd, s_owner.postrun_active,
                                      second)) {
        return;
    }
    err = breath_store_save_filter(&s_filter.record);
    breath_filter_checkpoint_done(&s_filter, err == ESP_OK);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "filter checkpoint not written: %s", esp_err_to_name(err));
    }
}

/** Pushes one graph point and commits the due filter record. Owner task only. */
static void history_and_store(uint64_t now_us)
{
    uint32_t second = (uint32_t)(now_us / 1000000u); /* Whole seconds of uptime. */
    uint32_t seq = s_history_seq + 1u;               /* Point sequence. */
    breath_point_t point;                            /* New graph point. */

    if (s_history_seq != 0u && second <= s_history_seq) {
        return;
    }
    memset(&point, 0, sizeof(point));
    point.s = second;
    point.c = s_owner.inputs.chamber.valid ? (int16_t)lround(s_owner.inputs.chamber.c * 10.0) : BREATH_DECI_INVALID;
    point.e = s_owner.inputs.element.valid ? (int16_t)lround(s_owner.inputs.element.c * 10.0) : BREATH_DECI_INVALID;
    point.t = s_owner.policy_out.target_c > 0 ? (int16_t)(s_owner.policy_out.target_c * 10) : BREATH_DECI_INVALID;
    point.f = (uint8_t)((s_owner.heater_cmd ? 1u : 0u) | (s_owner.blower_cmd ? 2u : 0u));
    s_history_seq = seq;
    breath_history_push(&s_history, &point);
    s_last_point = point;
    breath_filter_tracker_account(&s_filter, s_owner.blower_cmd);
    filter_checkpoint(second);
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
    pd_printer_snapshot_t printer;  /* Copied printer snapshot. */
    pd_relay_status_t relay;        /* Copied relay status. */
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
    sample_valid_until = breath_heater_abort_reason(&s_inputs, now_us) == BREATH_STOP_NONE
                             ? now_us + BREATH_SAMPLE_STALE_US
                             : 0u;
    breath_outputs_set_sample_valid(sample_valid_until);
    s_sample_valid_until_us = sample_valid_until;
    s_last_sample_us = now_us;

    breath_inputs_buttons(buttons);
    memset(&in, 0, sizeof(in));
    pd_settings_get(&settings);
    in.settings = settings.heater;
    pd_printer_get(&printer);
    pd_relay_status(&relay);
    breath_printer_view_update(&in.printer, &printer, &relay, (int64_t)now_us);
    in.chamber = sensor_from_ntc(&s_inputs.ntc[BREATH_ADC_ROLE_CHAMBER], now_us);
    in.element = sensor_from_ntc(&s_inputs.ntc[BREATH_ADC_ROLE_ELEMENT], now_us);
    in.deadline_ready = s_inputs.deadline_ready;
    in.watchdog_ready = s_inputs.watchdog_ready;
    in.driver_ok = s_inputs.driver_ok;
    in.strap_ok = s_strap.classification == BREATH_STRAP_LOW || s_strap.classification == BREATH_STRAP_HIGH;
    in.ota_active = s_inputs.ota_active;
    in.panel_pressed_mask = panel_pressed_mask(buttons);
    in.kill_generation = s_inputs.kill_generation;
    in.isr_off_seq = isr_seq;
    in.isr_off_us = isr_off_us;
    in.sample_valid_until_us = previous_sample_valid;
    breath_owner_step(&s_owner, &in, now_us, &effects);
    (void)apply_effects(&effects, now_us);
    history_and_store(now_us);
    publish_view(now_us);
}

/** Commits a new filter baseline. Owner task only; a change carries it alone. */
static breath_result_t execute_filter_reset(uint64_t now_us)
{
    breath_filter_record_t record; /* New baseline record. */

    if (!breath_filter_reset_record(&s_filter, s_owner.enabled, s_owner.heater_cmd, s_owner.postrun_active,
                                    &record)) {
        return breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_OWNER_UNAVAILABLE);
    }
    if (breath_store_save_filter(&record) != ESP_OK) {
        /* A failed save keeps the old baseline and the unknown or dirty state. */
        breath_filter_reset_done(&s_filter, &record, false, now_us / 1000000u);
        return breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_OWNER_UNAVAILABLE);
    }
    breath_filter_reset_done(&s_filter, &record, true, now_us / 1000000u);
    return breath_result_make(BREATH_STATUS_OK, BREATH_REASON_COMPLETED);
}

/**
 * Executes one whole change: validate the patch on a copy, check every runtime action on the scratch owner state,
 * then commit the settings in RAM, then commit the scratch owner state. A refusal at any step applies nothing.
 * Owner task only.
 */
static breath_result_t execute_change(const breath_change_t *change, uint64_t now_us)
{
    breath_result_t result = breath_result_make(BREATH_STATUS_OK, BREATH_REASON_COMPLETED); /* Result. */
    breath_request_t requests[3];  /* Runtime actions of this change. */
    size_t request_count = 0;      /* Runtime actions built. */
    breath_snapshot_t *current = &s_change_current; /* Owner state that breath_change_requests reads. */
    pd_settings_t *cand = &s_change_settings;       /* Candidate settings: current record plus the patch. */
    char err[96] = "";             /* Codec refusal text of this pass; the caller already reported it. */
    cJSON *root = NULL;            /* Settings patch root. */
    const cJSON *heater;           /* Patch "heater" member. */
    char *text = NULL;             /* Serialized patch. */
    bool has_settings;             /* The change holds a settings member. */

    has_settings = breath_change_has_settings(change);
    pd_settings_get(cand);
    if (has_settings) {
        root = cJSON_CreateObject();
        if (root == NULL || !breath_change_settings_json(change, root)) {
            cJSON_Delete(root);
            return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
        }
        heater = cJSON_GetObjectItemCaseSensitive(root, "heater");
        if (!breath_settings_patch(&cand->heater, heater, err, sizeof(err))) {
            cJSON_Delete(root);
            return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
        }
        text = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
        if (text == NULL) {
            return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
        }
    }
    memset(current, 0, sizeof(*current));
    current->enabled = s_owner.enabled;
    if (!breath_change_requests(change, current, requests, &request_count, err, sizeof(err))) {
        cJSON_free(text);
        return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
    }
    /* breath_change_requests admits a filter reset only alone: it is a filter baseline, not a runtime action. */
    if (request_count == 1u && requests[0].cmd == BREATH_CMD_FILTER_RESET) {
        cJSON_free(text);
        return execute_filter_reset(now_us);
    }
    if (request_count > 0u) {
        result = breath_owner_batch_check(&s_owner, &s_scratch, requests, request_count, &cand->heater, now_us);
        if (result.status >= BREATH_STATUS_BAD_REQUEST) {
            cJSON_free(text);
            return result;
        }
    }
    if (text != NULL) {
        uint32_t mask = 0;        /* Changed groups. */
        esp_err_t applied;        /* Settings commit result. */

        /* RAM only, no lock wait: a settings save in progress must not block this task or lapse the heater lease. */
        applied = pd_settings_try_apply_json(text, strlen(text), &mask, err, sizeof(err));
        cJSON_free(text);
        if (applied != ESP_OK) {
            if (applied == ESP_ERR_TIMEOUT) {
                return breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_SETTINGS_BUSY);
            }
            return applied == ESP_ERR_INVALID_STATE
                       ? breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_LOCKED)
                       : breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
        }
    }
    if (request_count > 0u) {
        s_owner = s_scratch;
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
    publish_view(now_us);
    (void)xSemaphoreTake(s_hub_lock, portMAX_DELAY);
    breath_hub_finish(&s_hub, item, result);
    (void)xSemaphoreGive(s_hub_lock);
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
            (void)xSemaphoreTake(s_wake, pdMS_TO_TICKS(wait_ms));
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
    if (s_hub_lock == NULL || s_view_lock == NULL || s_wake == NULL || s_ack == NULL) {
        ESP_LOGE(TAG, "cannot create the owner synchronization objects");
        return ESP_ERR_NO_MEM;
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

        s_boot_id = (uint32_t)(now / 1000u) ^ 0xB4EA7000u;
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
        /* Faults are RAM only: the history of this boot starts empty and no latch key is read or written. */
        memset(&s_faults, 0, sizeof(s_faults));
        s_faults.version = BREATH_RECORD_VERSION;
    }
    breath_hub_init(&s_hub);
    breath_hub_set_kill_generation(&s_hub, breath_outputs_kill_generation());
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
         * until the owner completes it. The owner refuses a queued request older than the admission window. */
        vTaskDelay(pdMS_TO_TICKS(WAIT_POLL_MS));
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
        pd_settings_t cand;          /* Candidate settings: current record plus the patch. */
        cJSON *root;                 /* Settings patch root. */
        const cJSON *heater;         /* Patch "heater" member. */

        /* Pre-validate the patch on a copy so a bad value returns its codec text here. The owner validates again. */
        root = cJSON_CreateObject();
        if (root == NULL || !breath_change_settings_json(change, root)) {
            cJSON_Delete(root);
            if (err != NULL && err_len > 0) {
                snprintf(err, err_len, "%s", "out of memory");
            }
            return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
        }
        heater = cJSON_GetObjectItemCaseSensitive(root, "heater");
        pd_settings_get(&cand);
        if (!breath_settings_patch(&cand.heater, heater, err, err_len)) {
            cJSON_Delete(root);
            return breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
        }
        cJSON_Delete(root);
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
    copied = breath_history_get(&s_view.history, after, limit, page);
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
    *out = s_view.faults;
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
    case BREATH_REASON_SETTINGS_BUSY:
        return "settings are being saved; send the change again";
    default:
        return "the request failed";
    }
}
