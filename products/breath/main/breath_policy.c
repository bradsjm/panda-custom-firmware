/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure mode policy of the Breath heater. Slice A freeze: this file holds the frozen enum wire names and a safe
 * placeholder policy that requests no demand. Slice C replaces the placeholder with the full state machine.
 * Owner: Breath product, Slice C. Contract: system contract 2 and 10.2.
 */
#include <stddef.h>
#include <string.h>

#include "breath_policy.h"

/** Frozen wire names of breath_op_state_t, in enum order. */
static const char *const k_op_names[BREATH_OP_COUNT] = {
    "off", "auto_wait", "filter", "heating", "hold", "purge", "cooldown", "fault", "update",
};

/** Frozen wire names of breath_op_reason_t, in enum order. */
static const char *const k_reason_names[BREATH_REASON_COUNT] = {
    "none", "user", "no_printer", "link", "reconnect", "idle", "bed_low", "rearm", "below_heat",
    "material_off", "material_unknown", "old_relay", "unconfirmed", "job_lock", "target_zero", "rising",
    "pause", "stale", "error", "dry_ready", "dry_done", "purge", "cooldown", "update",
};

/** Frozen wire names of breath_inhibit_code_t, in enum order. */
static const char *const k_inhibit_names[BREATH_INHIBIT_CODE_COUNT] = {
    "none", "not_ready", "sensor", "strap", "timer", "link", "stale", "reconnect", "pause", "error",
    "rearm", "dry_done", "update", "material_off", "material_unknown", "old_relay", "unconfirmed",
    "job_lock", "target_zero", "no_printer",
};

/** Frozen wire names of breath_fault_code_t, in enum order. */
static const char *const k_fault_names[BREATH_FAULT_COUNT] = {
    "none", "sensor_open", "sensor_short", "sensor_adc", "stale", "lease", "driver", "owner",
};

/** Frozen wire names of breath_led_state_t, in enum order. */
static const char *const k_led_names[BREATH_LED_STATE_COUNT] = {"off", "on", "blink1", "blink2"};

/** Frozen wire names of breath_target_source_t, in enum order. */
static const char *const k_target_names[] = {"none", "shared", "class", "dry"};

/** Frozen wire names of breath_material_class_t, in enum order. */
static const char *const k_class_names[BREATH_MATERIAL_CLASS_COUNT] = {
    "pla", "petg", "tpu", "abs", "asa", "pc", "pa", "other",
};

/** Frozen wire names of breath_dry_preset_t, in enum order. */
static const char *const k_dry_names[] = {"pla", "petg", "custom"};

/** Frozen wire names of breath_material_meta_t, in enum order. */
static const char *const k_meta_names[] = {"ok", "missing", "unknown", "none", "unconfirmed", "old_relay"};

/** Frozen wire names of breath_field_state_t, in enum order. */
static const char *const k_field_names[] = {"fresh", "stale", "missing", "unconfirmed"};

const char *breath_op_name(breath_op_state_t op)
{
    return (op >= 0 && op < BREATH_OP_COUNT) ? k_op_names[op] : "unknown";
}

const char *breath_reason_name(breath_op_reason_t reason)
{
    return (reason >= 0 && reason < BREATH_REASON_COUNT) ? k_reason_names[reason] : "none";
}

const char *breath_inhibit_name(breath_inhibit_code_t inhibit)
{
    return (inhibit > BREATH_INHIBIT_CODE_NONE && inhibit < BREATH_INHIBIT_CODE_COUNT) ? k_inhibit_names[inhibit]
                                                                                      : NULL;
}

const char *breath_fault_name(breath_fault_code_t fault)
{
    return (fault > BREATH_FAULT_CODE_NONE && fault < BREATH_FAULT_COUNT) ? k_fault_names[fault] : NULL;
}

const char *breath_led_name(breath_led_state_t led)
{
    return (led >= 0 && led < BREATH_LED_STATE_COUNT) ? k_led_names[led] : "off";
}

const char *breath_target_source_name(breath_target_source_t source)
{
    return ((size_t)source < sizeof(k_target_names) / sizeof(k_target_names[0])) ? k_target_names[source] : "none";
}

const char *breath_class_name(breath_material_class_t cls)
{
    return (cls >= 0 && cls < BREATH_MATERIAL_CLASS_COUNT) ? k_class_names[cls] : "other";
}

const char *breath_dry_preset_name(breath_dry_preset_t preset)
{
    return ((size_t)preset < sizeof(k_dry_names) / sizeof(k_dry_names[0])) ? k_dry_names[preset] : "pla";
}

const char *breath_meta_name(breath_material_meta_t meta)
{
    return ((size_t)meta < sizeof(k_meta_names) / sizeof(k_meta_names[0])) ? k_meta_names[meta] : "unknown";
}

const char *breath_field_state_name(breath_field_state_t state)
{
    return ((size_t)state < sizeof(k_field_names) / sizeof(k_field_names[0])) ? k_field_names[state] : "missing";
}

/** Copies s to out, uppercases it, and stops at the output bound. */
static void upper_copy(const char *s, char *out, size_t out_len)
{
    size_t i = 0;

    if (out_len == 0u) {
        return;
    }
    for (; s != NULL && s[i] != '\0' && i + 1u < out_len; i++) {
        char c = s[i];

        if (c >= 'a' && c <= 'z') {
            c = (char)(c - 'a' + 'A');
        }
        out[i] = c;
    }
    out[i] = '\0';
}

/** Maps one material token to a class. Returns false for an unrecognized token. */
static bool token_class(const char *token, breath_material_class_t *cls)
{
    if (token[0] == '\0' || strcmp(token, "FILLED") == 0 || strcmp(token, "CF") == 0 ||
        strcmp(token, "GF") == 0 || strcmp(token, "CARBON") == 0 || strcmp(token, "GLASS") == 0 ||
        strcmp(token, "FIBER") == 0 || strcmp(token, "BASIC") == 0 || strcmp(token, "MATTE") == 0) {
        return false;
    }
    if (strcmp(token, "PLA") == 0) {
        *cls = BREATH_CLASS_PLA;
    } else if (strcmp(token, "PETG") == 0 || strcmp(token, "PCTG") == 0) {
        *cls = BREATH_CLASS_PETG;
    } else if (strcmp(token, "TPU") == 0 || strcmp(token, "TPE") == 0) {
        *cls = BREATH_CLASS_TPU;
    } else if (strcmp(token, "ABS") == 0) {
        *cls = BREATH_CLASS_ABS;
    } else if (strcmp(token, "ASA") == 0) {
        *cls = BREATH_CLASS_ASA;
    } else if (strcmp(token, "PC") == 0) {
        *cls = BREATH_CLASS_PC;
    } else if (strcmp(token, "PA") == 0 || strcmp(token, "NYLON") == 0 || strncmp(token, "PA6", 3u) == 0 ||
               strncmp(token, "PA12", 4u) == 0) {
        *cls = BREATH_CLASS_PA;
    } else {
        return false;
    }
    return true;
}

/** Classifies a resolved material name. Returns true when a known class matched. */
static bool material_classify(const char *name, breath_material_class_t *cls)
{
    char buf[BREATH_MATERIAL_LEN]; /* Uppercased material name. */
    char *token;                   /* Current token. */
    char *save = NULL;             /* Tokenizer cursor. */

    upper_copy(name, buf, sizeof(buf));
    for (token = strtok_r(buf, " -_/+", &save); token != NULL; token = strtok_r(NULL, " -_/+", &save)) {
        if (token_class(token, cls)) {
            return true;
        }
    }
    *cls = BREATH_CLASS_OTHER;
    return false;
}

/** Applies the hysteresis rule to one measured-bed trigger. */
static bool trigger_held(float bed_c, int8_t trigger_c, bool was_on)
{
    if (bed_c > (float)trigger_c) {
        return true;
    }
    return was_on && bed_c > (float)(trigger_c - BREATH_TRIGGER_HYSTERESIS_C);
}

/**
 * Returns the Auto target of one class: the configured class target, or 0 when it is not positive. The On target
 * (settings->target_c) does not limit Auto.
 */
static int16_t class_target(const breath_settings_t *settings, breath_material_class_t cls)
{
    int16_t cls_target = settings->classes[cls].target_c; /* Selected class target. */

    return cls_target > 0 ? cls_target : 0;
}

/** Resets the job-scoped policy fields when the printer reports a new job. */
static void follow_job(breath_policy_state_t *state, const breath_printer_view_t *printer)
{
    if (!state->job_known || state->job_gen != printer->job_gen) {
        state->job_known = true;
        state->job_gen = printer->job_gen;
        state->job_rearmed = false;
        state->job_error_block = false;
        state->purge_armed = false;
        state->purge_running = false;
        state->purge_end_us = 0u;
        state->job_class_count = 0u;
        state->job_lock = false;
        memset(state->job_classes, 0, sizeof(state->job_classes));
    }
}

/** Records one class as active in the current job. A filter-only class locks automatic heat for the job. */
static void job_observe(breath_policy_state_t *state, const breath_settings_t *settings, breath_material_class_t cls)
{
    uint8_t i; /* Class-list index. */
    bool known = false; /* The class is already recorded. */

    for (i = 0; i < state->job_class_count; i++) {
        if (state->job_classes[i] == cls) {
            known = true;
            break;
        }
    }
    if (!known && state->job_class_count < BREATH_MATERIAL_CLASS_COUNT) {
        state->job_classes[state->job_class_count++] = cls;
    }
    if (!settings->classes[cls].heat) {
        state->job_lock = true;
    }
}

/** Returns the lowest permitted target across the classes observed in this job. */
static int16_t job_target(const breath_settings_t *settings, const breath_policy_state_t *state)
{
    int16_t target = 0; /* Lowest target seen so far. */
    uint8_t i;          /* Class-list index. */

    if (state->job_lock) {
        return 0;
    }
    for (i = 0; i < state->job_class_count; i++) {
        int16_t cls_target = class_target(settings, state->job_classes[i]); /* Class target of this job class. */

        if (cls_target > 0 && (target == 0 || cls_target < target)) {
            target = cls_target;
        }
    }
    return target;
}

/** Fills the safe idle decision. */
static void decide_idle(breath_policy_out_t *out)
{
    out->demand = BREATH_DEMAND_NONE;
    out->target_c = 0;
    out->cls = BREATH_CLASS_OTHER;
    out->cls_valid = false;
    out->cls_target_c = 0;
    out->src = BREATH_TARGET_NONE;
    out->op = BREATH_OP_OFF;
    out->reason = BREATH_REASON_USER;
    out->has_inhibit = false;
    out->inhibit = BREATH_INHIBIT_CODE_NONE;
    out->purge_started = false;
    out->purge_ended = false;
}

/** Adds the printer interlocks of contract 2.6. Returns true when a hold owns the pass. */
static bool printer_hold(const breath_printer_view_t *printer, breath_policy_state_t *state,
                         breath_policy_out_t *out)
{
    if (!printer->bound) {
        if (printer->meta == BREATH_META_OLD_RELAY) {
            out->op = BREATH_OP_HOLD;
            out->reason = BREATH_REASON_OLD_RELAY;
            out->has_inhibit = true;
            out->inhibit = BREATH_INHIBIT_CODE_OLD_RELAY;
            return true;
        }
        return false;
    }
    if (printer->error) {
        state->job_error_block = true;
        state->job_rearmed = false; /* A new error after a re-arm needs another explicit re-arm. */
        out->op = BREATH_OP_HOLD;
        out->reason = BREATH_REASON_ERROR;
        out->has_inhibit = true;
        out->inhibit = BREATH_INHIBIT_CODE_ERROR;
        return true;
    }
    if (state->job_error_block && !state->job_rearmed) {
        out->op = BREATH_OP_HOLD;
        out->reason = BREATH_REASON_REARM;
        out->has_inhibit = true;
        out->inhibit = BREATH_INHIBIT_CODE_REARM;
        return true;
    }
    if (printer->paused) {
        out->op = BREATH_OP_HOLD;
        out->reason = BREATH_REASON_PAUSE;
        out->has_inhibit = true;
        out->inhibit = BREATH_INHIBIT_CODE_PAUSE;
        return true;
    }
    if (!printer->live) {
        out->op = BREATH_OP_HOLD;
        out->reason = printer->bed.state == BREATH_FIELD_STALE ? BREATH_REASON_STALE : BREATH_REASON_LINK;
        out->has_inhibit = true;
        out->inhibit = printer->bed.state == BREATH_FIELD_STALE ? BREATH_INHIBIT_CODE_STALE
                                                                : BREATH_INHIBIT_CODE_LINK;
        return true;
    }
    if (printer->phase.state == BREATH_FIELD_UNCONFIRMED ||
        printer->material_field.state == BREATH_FIELD_UNCONFIRMED) {
        out->op = BREATH_OP_HOLD;
        out->reason = BREATH_REASON_RECONNECT;
        out->has_inhibit = true;
        out->inhibit = BREATH_INHIBIT_CODE_RECONNECT;
        return true;
    }
    return false;
}

uint8_t breath_dry_hours(const breath_dry_settings_t *dry)
{
    if (dry == NULL) {
        return 0;
    }
    if (dry->preset == BREATH_DRY_PLA) {
        return BREATH_DRY_PLA_H;
    }
    if (dry->preset == BREATH_DRY_PETG) {
        return BREATH_DRY_PETG_H;
    }
    return dry->custom_h;
}

int16_t breath_dry_target_c(const breath_dry_settings_t *dry)
{
    if (dry == NULL) {
        return 0;
    }
    if (dry->preset == BREATH_DRY_PLA) {
        return BREATH_DRY_PLA_C;
    }
    if (dry->preset == BREATH_DRY_PETG) {
        return BREATH_DRY_PETG_C;
    }
    return dry->custom_c;
}

void breath_policy_init(breath_policy_state_t *state, breath_policy_out_t *out)
{
    if (state != NULL) {
        *state = (breath_policy_state_t){0};
    }
    if (out != NULL) {
        *out = (breath_policy_out_t){0};
        decide_idle(out);
        out->op = BREATH_OP_AUTO_WAIT;
        out->reason = BREATH_REASON_NATIVE_NONE;
    }
}

breath_op_state_t breath_policy_step(const breath_settings_t *settings, const breath_printer_view_t *printer,
                                     const breath_sensor_view_t *chamber, breath_mode_t mode, bool enabled,
                                     uint64_t now_us, breath_policy_state_t *state, breath_policy_out_t *out)
{
    bool want_filter = false;       /* Filtration demand. */
    bool want_heat = false;         /* Heating eligibility. */
    bool hold = false;              /* A priority hold owns the pass. */
    int16_t target = 0;             /* Effective target. */
    breath_target_source_t src = BREATH_TARGET_NONE; /* Target source. */
    breath_material_class_t cls = BREATH_CLASS_OTHER; /* Class of the active material. */
    bool class_known = false;       /* A known material class matched. */

    if (state == NULL || out == NULL || settings == NULL) {
        if (out != NULL) {
            decide_idle(out);
        }
        return BREATH_OP_OFF;
    }
    (void)chamber;
    decide_idle(out);
    if (printer == NULL) {
        static const breath_printer_view_t none = {0}; /* No printer data. */
        printer = &none;
    }
    follow_job(state, printer);

    if (mode == BREATH_MODE_OFF || !enabled) {
        if (state->purge_running) {
            state->purge_running = false;
            out->purge_ended = true;
        }
        state->dry_running = false;
        state->filter_demand = false;
        state->heat_demand = false;
        return BREATH_OP_OFF;
    }

    if (mode == BREATH_MODE_DRY) {
        target = breath_dry_target_c(&settings->dry);
        src = BREATH_TARGET_DRY;
        if (state->dry_running) {
            if (now_us >= state->dry_end_us) {
                state->dry_running = false;
                out->op = BREATH_OP_HOLD;
                out->reason = BREATH_REASON_DRY_DONE;
                out->has_inhibit = true;
                out->inhibit = BREATH_INHIBIT_CODE_DRY_DONE;
                out->target_c = target;
                out->src = src;
                return out->op;
            }
            want_heat = target > 0;
        } else {
            out->op = BREATH_OP_HOLD;
            out->reason = BREATH_REASON_DRY_READY;
            out->target_c = target;
            out->src = src;
            return out->op;
        }
        hold = printer_hold(printer, state, out);
        if (hold) {
            out->target_c = target;
            out->src = src;
            out->demand = printer->paused ? BREATH_DEMAND_FILTER : BREATH_DEMAND_NONE;
            return out->op;
        }
        out->demand = want_heat ? BREATH_DEMAND_HEAT : BREATH_DEMAND_NONE;
        out->target_c = target;
        out->src = src;
        out->op = want_heat ? BREATH_OP_HEATING : BREATH_OP_HOLD;
        out->reason = want_heat ? BREATH_REASON_RISING : BREATH_REASON_TARGET_ZERO;
        return out->op;
    }

    if (mode == BREATH_MODE_ON) {
        target = settings->target_c;
        src = BREATH_TARGET_SHARED;
        hold = printer_hold(printer, state, out);
        if (hold) {
            out->target_c = target;
            out->src = src;
            out->demand = printer->paused ? BREATH_DEMAND_FILTER : BREATH_DEMAND_NONE;
            return out->op;
        }
        if (target <= 0) {
            out->op = BREATH_OP_HOLD;
            out->reason = BREATH_REASON_TARGET_ZERO;
            out->has_inhibit = true;
            out->inhibit = BREATH_INHIBIT_CODE_TARGET_ZERO;
            out->src = BREATH_TARGET_NONE;
            return out->op;
        }
        want_heat = true;
        out->demand = BREATH_DEMAND_HEAT;
        out->target_c = target;
        out->src = src;
        out->op = BREATH_OP_HEATING;
        out->reason = BREATH_REASON_RISING;
        return out->op;
    }

    /* Auto: priority order of contract 2.1, priority 5 and 6 before the mode policy. */
    if (!printer->bound) {
        out->op = BREATH_OP_AUTO_WAIT;
        out->reason = BREATH_REASON_NO_PRINTER;
        out->has_inhibit = true;
        out->inhibit = BREATH_INHIBIT_CODE_NO_PRINTER;
        return out->op;
    }
    /* The Auto target is the lowest class target observed in this job. */
    target = job_target(settings, state);
    hold = printer_hold(printer, state, out);
    if (hold) {
        out->demand = printer->paused && state->filter_demand ? BREATH_DEMAND_FILTER : BREATH_DEMAND_NONE;
        return out->op;
    }
    material_classify(printer->material, &cls);
    class_known = cls != BREATH_CLASS_OTHER;
    out->cls = cls;
    out->cls_valid = class_known;
    out->cls_target_c = class_known ? class_target(settings, cls) : 0;
    if (!printer->job_active) {
        if (state->purge_armed && !state->purge_running && settings->purge_s > 0u) {
            state->purge_running = true;
            state->purge_end_us = now_us + (uint64_t)settings->purge_s * 1000000ull;
            out->purge_started = true;
        }
        if (state->purge_running) {
            if (now_us >= state->purge_end_us) {
                state->purge_running = false;
                state->purge_armed = false;
                out->purge_ended = true;
            } else {
                out->demand = BREATH_DEMAND_FILTER;
                out->op = BREATH_OP_PURGE;
                out->reason = BREATH_REASON_PURGE;
                return out->op;
            }
        }
        state->purge_armed = false;
        out->op = BREATH_OP_AUTO_WAIT;
        out->reason = BREATH_REASON_IDLE;
        return out->op;
    }
    state->purge_armed = true;
    state->purge_running = false;
    if (printer->meta != BREATH_META_OK) {
        if (printer->meta == BREATH_META_MISSING || printer->meta == BREATH_META_OLD_RELAY) {
            out->op = BREATH_OP_FILTER;
            out->reason = BREATH_REASON_OLD_RELAY;
            out->has_inhibit = true;
            out->inhibit = BREATH_INHIBIT_CODE_OLD_RELAY;
        } else if (printer->meta == BREATH_META_UNCONFIRMED) {
            out->op = BREATH_OP_HOLD;
            out->reason = BREATH_REASON_UNCONFIRMED;
            out->has_inhibit = true;
            out->inhibit = BREATH_INHIBIT_CODE_UNCONFIRMED;
        } else {
            out->op = BREATH_OP_FILTER;
            out->reason = BREATH_REASON_MATERIAL_UNKNOWN;
            out->has_inhibit = true;
            out->inhibit = BREATH_INHIBIT_CODE_MATERIAL_UNKNOWN;
        }
        state->filter_demand = trigger_held(printer->bed_c, settings->filter_trig_c, state->filter_demand);
        state->heat_demand = false;
        if (state->filter_demand) {
            out->demand = BREATH_DEMAND_FILTER;
        }
        return out->op;
    }
    job_observe(state, settings, cls);

    want_filter = trigger_held(printer->bed_c, settings->filter_trig_c, state->filter_demand);
    want_heat = trigger_held(printer->bed_c, settings->heat_trig_c, state->heat_demand);
    state->filter_demand = want_filter;
    state->heat_demand = want_heat;
    if (!want_filter && !want_heat) {
        out->op = BREATH_OP_AUTO_WAIT;
        out->reason = BREATH_REASON_BED_LOW;
        return out->op;
    }
    target = job_target(settings, state);
    out->target_c = target;
    out->src = target > 0 ? BREATH_TARGET_CLASS : BREATH_TARGET_NONE;
    out->demand = BREATH_DEMAND_FILTER;
    out->op = BREATH_OP_FILTER;
    out->reason = BREATH_REASON_BELOW_HEAT;
    if (want_heat && class_known && settings->classes[cls].heat && !state->job_lock && !state->job_error_block) {
        if (target <= 0) {
            out->reason = BREATH_REASON_TARGET_ZERO;
            out->has_inhibit = true;
            out->inhibit = BREATH_INHIBIT_CODE_TARGET_ZERO;
        } else if (printer->bed.state != BREATH_FIELD_FRESH || printer->bed.age_s >= BREATH_PRINTER_STALE_S) {
            state->heat_demand = false;
            out->demand = want_filter ? BREATH_DEMAND_FILTER : BREATH_DEMAND_NONE;
            out->op = want_filter ? BREATH_OP_FILTER : BREATH_OP_HOLD;
            out->reason = BREATH_REASON_STALE;
            out->has_inhibit = true;
            out->inhibit = BREATH_INHIBIT_CODE_STALE;
        } else {
            out->demand = BREATH_DEMAND_HEAT;
            out->op = BREATH_OP_HEATING;
            out->reason = BREATH_REASON_RISING;
        }
    } else if (want_heat && !class_known) {
        out->reason = BREATH_REASON_MATERIAL_UNKNOWN;
        out->has_inhibit = true;
        out->inhibit = BREATH_INHIBIT_CODE_MATERIAL_UNKNOWN;
    } else if (want_heat && !settings->classes[cls].heat) {
        out->reason = BREATH_REASON_MATERIAL_OFF;
        out->has_inhibit = true;
        out->inhibit = BREATH_INHIBIT_CODE_MATERIAL_OFF;
    } else if (want_heat && state->job_lock) {
        out->reason = BREATH_REASON_JOB_LOCK;
        out->has_inhibit = true;
        out->inhibit = BREATH_INHIBIT_CODE_JOB_LOCK;
    } else if (want_heat) {
        out->reason = BREATH_REASON_MATERIAL_UNKNOWN;
        out->has_inhibit = true;
        out->inhibit = BREATH_INHIBIT_CODE_MATERIAL_UNKNOWN;
    }
    return out->op;
}

void breath_policy_rearm(breath_policy_state_t *state)
{
    if (state != NULL) {
        state->job_error_block = false;
        state->job_rearmed = true;
    }
}
