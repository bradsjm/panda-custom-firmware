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
#include "breath_inputs.h"
#include "breath_inventory.h"
#include "breath_settings.h"
#include "breath_outputs.h"
#include "breath_printer.h"
#include "breath_store.h"
#include "breath_history.h"

/** Log tag of the owner. */
static const char *TAG = "breath_ctl";
/** Owner task stack in bytes: the state machine, one snapshot build, and one log line. */
#define OWNER_STACK 4096
/** Owner task priority. */
#define OWNER_PRIORITY 5
/** Longest wait for the first owner pass in milliseconds. */
#define START_WAIT_MS 1000
/** Poll interval of the API waiter in milliseconds. */
#define WAIT_POLL_MS 2
/** Largest number of queued requests that the owner executes in one pass. */
#define REQUESTS_PER_PASS 4
/** Extra wait beyond the admission window before the API waiter gives up, in microseconds. */
#define WAIT_GUARD_US 50000

/** Snapshot of the owner data that the HTTP task copies. */
typedef struct {
    breath_output_snapshot_t outputs;               /**< Output-owner snapshot. */
    breath_ntc_sample_t ntc[BREATH_ADC_CHANNEL_COUNT]; /**< Latest converted samples. */
    breath_zc_snapshot_t zero_cross;                /**< Latest zero-cross statistics. */
    breath_button_report_t buttons[BREATH_BUTTON_COUNT]; /**< Latest button records. */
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
/** Boot inventory, immutable after breath_control_start(). */
static breath_inventory_t s_inventory;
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
    out->target.shared_c = s_owner.inputs.settings.target_c;
    out->target.class_valid = s_owner.policy_out.cls_valid;
    out->target.class_c = s_owner.policy_out.cls_target_c;
    out->chamber = s_owner.inputs.chamber;
    out->element = s_owner.inputs.element;
    out->heater_on = s_owner.heater_cmd;
    out->blower_on = s_owner.blower_cmd;
    /* Compatibility shapes of release 0.2: no foldback mechanism and no forced-heating session remain. */
    out->foldback = false;
    out->have_session_left = false;
    out->session_left_s = 0u;
    out->dry.preset = s_owner.inputs.settings.dry.preset;
    out->dry.target_c = s_owner.policy_out.target_c;
    out->dry.hours = s_owner.inputs.settings.dry.custom_h;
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
    out->filter.life_h = s_owner.inputs.settings.filter_life_h;
    out->filter.left_h = out->filter.life_h > out->filter.used_h ? out->filter.life_h - out->filter.used_h : 0.0f;
    out->filter.due = out->filter.used_valid && out->filter.used_h >= (float)out->filter.life_h;
    out->filter.persist_ok = s_filter.persist_ok;
    out->fault.latched = s_owner.safety.latched;
    out->fault.code = s_owner.safety.fault;
    out->fault.have_seq = s_owner.fault_seq != 0u;
    out->fault.seq = s_owner.fault_seq;
    /* Faults are RAM only: the history and the clear admission keep their shapes with fixed values. */
    out->fault.persist_ok = false;
    out->fault.clear.ready = false;
    out->fault.clear.have_block = false;
    out->fault.clear.have_wait = false;
    out->fault.clear.wait_s = 0u;
    out->fault.clear.ack = false;
    memset(out->fault.clear.block, 0, sizeof(out->fault.clear.block));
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
    /* No detector measurements: the RAM history publishes an empty m object. */
    entry->measurement_count = 0u;
    s_faults.sequence = s_owner.fault_seq;
    s_faults.count = s_faults.count < BREATH_FAULT_HISTORY_MAX ? s_faults.count + 1u : BREATH_FAULT_HISTORY_MAX;
}

/** Copies the latest owner data into the view. Owner task only. */
static void publish_view(uint64_t now_us)
{
    breath_output_snapshot_t outputs; /* Output snapshot under construction. */
    breath_zc_snapshot_t zero_cross;  /* Zero-cross snapshot under construction. */
    breath_button_report_t buttons[BREATH_BUTTON_COUNT]; /* Button records under construction. */
    breath_snapshot_t native;         /* Native snapshot under construction. */

    update_fault_history(now_us);
    memset(&outputs, 0, sizeof(outputs));
    outputs.state = s_owner.safety.latched ? BREATH_OUTPUT_LOCKED : (s_owner.heater_cmd ? BREATH_OUTPUT_HEATER_PULSE
                                                                                       : BREATH_OUTPUT_IDLE);
    outputs.heater_commanded_on = s_owner.heater_cmd;
    outputs.blower_commanded_on = s_owner.blower_cmd;
    outputs.heater_inhibit = s_owner.safety_out.heat_allowed ? BREATH_INHIBIT_NONE : (breath_inhibit_t)s_owner.safety_out.inhibit_code;
    outputs.heater_admission_ready = s_owner.safety_out.heat_allowed;
    breath_inputs_zero_cross(now_us, &zero_cross);
    breath_inputs_buttons(buttons);
    build_native(&native, now_us);
    (void)xSemaphoreTake(s_view_lock, portMAX_DELAY);
    s_view.outputs = outputs;
    memcpy(s_view.ntc, s_inputs.ntc, sizeof(s_view.ntc));
    s_view.zero_cross = zero_cross;
    memcpy(s_view.buttons, buttons, sizeof(s_view.buttons));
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

/** Executes one native request and completes its slot. Probe output tests never reach the owner. */
static void execute_request(const breath_queue_item_t *item, uint64_t now_us)
{
    breath_result_t result = breath_result_make(BREATH_STATUS_OK, BREATH_REASON_COMPLETED); /* Result. */

    if (!breath_probe_output_supported(item->request.kind)) {
        result = breath_result_make(BREATH_STATUS_UNKNOWN, BREATH_REASON_BAD_ARGUMENT);
    } else {
        switch (item->request.cmd) {
        case BREATH_CMD_MODE:
            breath_owner_set_mode(&s_owner, item->request.mode, item->request.enable, item->request.rearm, now_us);
            break;
        case BREATH_CMD_ENABLE:
            if (!breath_owner_set_enabled(&s_owner, item->request.enable, false, now_us)) {
                result = breath_result_make(BREATH_STATUS_CONFLICT, BREATH_REASON_LOCKED);
            }
            break;
        case BREATH_CMD_DRYING_START:
            if (s_owner.selected == BREATH_MODE_DRY) {
                uint8_t hours = s_owner.inputs.settings.dry.preset == BREATH_DRY_PLA ? BREATH_DRY_PLA_H
                                : s_owner.inputs.settings.dry.preset == BREATH_DRY_PETG ? BREATH_DRY_PETG_H
                                                                                        : s_owner.inputs.settings.dry.custom_h;
                if (!breath_owner_drying_start(&s_owner, hours, now_us)) {
                    result = breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
                }
            }
            break;
        case BREATH_CMD_DRYING_STOP:
            breath_owner_drying_stop(&s_owner);
            break;
        case BREATH_CMD_FILTER_RESET:
            {
                breath_filter_record_t record; /* New baseline record. */

                if (!breath_filter_reset_record(&s_filter, s_owner.enabled, s_owner.heater_cmd,
                                                s_owner.postrun_active, &record)) {
                    result = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_OWNER_UNAVAILABLE);
                    break;
                }
                if (breath_store_save_filter(&record) != ESP_OK) {
                    /* A failed save keeps the old baseline and the unknown or dirty state. */
                    breath_filter_reset_done(&s_filter, &record, false, now_us / 1000000u);
                    result = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_OWNER_UNAVAILABLE);
                    break;
                }
                breath_filter_reset_done(&s_filter, &record, true, now_us / 1000000u);
            }
            break;
        case BREATH_CMD_FAULT_CLEAR:
            /* The command is an alias for Off. The ack member of the old guarded clear is ignored. */
            (void)breath_owner_set_enabled(&s_owner, false, false, now_us);
            break;
        case BREATH_CMD_PRINTER_SCAN:
        case BREATH_CMD_PRINTER_REFRESH:
        case BREATH_CMD_PRINTER_DISCONNECT:
            result = breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_OWNER_UNAVAILABLE);
            break;
        case BREATH_CMD_NONE:
        default:
            result = breath_result_make(BREATH_STATUS_BAD_REQUEST, BREATH_REASON_BAD_ARGUMENT);
            break;
        }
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
    (void)breath_inventory_read(&s_inventory);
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

void breath_control_get(breath_probe_snapshot_t *out)
{
    static const int k_button_gpio[BREATH_BUTTON_COUNT] = {BREATH_PIN_BUTTON_DRY, BREATH_PIN_BUTTON_AUTO,
                                                           BREATH_PIN_BUTTON_POWER, BREATH_PIN_BUTTON_ON};
    unsigned i; /* Channel index. */

    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->now_us = (uint64_t)esp_timer_get_time();
    out->uptime_ms = out->now_us / 1000u;
    out->ready = atomic_load(&s_ready);
    out->ota_active = atomic_load(&s_ota_active);
    out->gpio18 = breath_outputs_entry_state();
    out->inventory = s_inventory;
    out->strap = s_strap;
    out->adc.unit = BREATH_ADC_UNIT;
    out->adc.bit_width = BREATH_ADC_BIT_WIDTH;
    out->adc.attenuation_db = BREATH_ADC_ATTEN_DB;
    out->adc.supply_mv_assumed = BREATH_ADC_SUPPLY_MV;
    out->adc.sample_period_ms = BREATH_ADC_SAMPLE_PERIOD_MS;
    out->button_count = BREATH_BUTTON_COUNT;
    /* A failed owner start can leave the view lock absent. The report then keeps the zeroed view and the owner-unavailable inhibit below. */
    if (s_view_lock != NULL) {
        (void)xSemaphoreTake(s_view_lock, portMAX_DELAY);
        out->snapshot_seq = s_view.sequence;
        out->outputs = s_view.outputs;
        out->zero_cross = s_view.zero_cross;
        memcpy(out->buttons, s_view.buttons, sizeof(out->buttons));
        memcpy(out->adc.channels, s_view.ntc, sizeof(out->adc.channels));
        (void)xSemaphoreGive(s_view_lock);
    }
    for (i = 0; i < BREATH_ADC_CHANNEL_COUNT; i++) {
        out->adc.channels[i].channel = (uint8_t)i;
        out->adc.channels[i].gpio = (uint8_t)i;
        out->adc.channels[i].role = i == BREATH_ADC_ROLE_ELEMENT ? BREATH_ADC_ROLE_ELEMENT : BREATH_ADC_ROLE_CHAMBER;
    }
    for (i = 0; i < BREATH_BUTTON_COUNT; i++) {
        /* The report always names the four board buttons, also before the owner's first pass. */
        out->buttons[i].gpio = k_button_gpio[i];
        out->buttons[i].active_low = true;
    }
    if (!out->ready) {
        out->outputs.state = BREATH_OUTPUT_IDLE;
        out->outputs.heater_admission_ready = false;
        out->outputs.heater_inhibit = BREATH_INHIBIT_OWNER_UNAVAILABLE;
    }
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
    if (!breath_probe_output_supported(request->kind)) {
        /* /api/probe is read-only in the full firmware: the thermostat is the only output path. */
        return breath_result_make(BREATH_STATUS_UNKNOWN, BREATH_REASON_BAD_ARGUMENT);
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
        if (now > queued_us + BREATH_CMD_WAIT_US + WAIT_GUARD_US) {
            (void)xSemaphoreTake(s_hub_lock, portMAX_DELAY);
            breath_hub_release(&s_hub, slot, generation);
            (void)xSemaphoreGive(s_hub_lock);
            return breath_result_make(BREATH_STATUS_UNAVAILABLE, BREATH_REASON_EXPIRED);
        }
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
    case BREATH_REASON_STARTED:
    case BREATH_REASON_COMPLETED:
    case BREATH_REASON_ALREADY_OFF:
    case BREATH_REASON_STOP_REQUESTED:
    case BREATH_REASON_NONE:
        return "";
    case BREATH_REASON_ACTIVE_TEST:
        return "another output test is running";
    case BREATH_REASON_PULSE_CONSUMED:
        return "the heater pulse is already used in this boot";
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
    default:
        return "the request failed";
    }
}
