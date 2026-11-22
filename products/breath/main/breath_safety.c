/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure safety admission and stop decision of the Breath heater (system contract 3). One pass checks sample
 * validity, staleness, table bounds, the reference strap, the printer holds, and output readiness. A latch refuses
 * heat until the operator takes the unit off. Hardware covers the thermal protection: a bonded thermal cutoff, a
 * self-limiting PTC, and a fuse. This unit does not duplicate it.
 * Owner: Breath product, Slice C. Contract: system contract 3 and 10.2.
 */
#include "breath_safety.h"

#include <math.h>

/** Largest accepted sample age in milliseconds. At or above this value the sample is stale. */
#define SAFETY_SAMPLE_MAX_AGE_MS 100u

/** Returns the sensor category of a conversion fault. */
static breath_fault_code_t fault_of_sensor(const breath_sensor_view_t *view)
{
    switch (view->fault) {
    case BREATH_NTC_FAULT_OPEN:
        return BREATH_FAULT_SENSOR_OPEN;
    case BREATH_NTC_FAULT_SHORT:
        return BREATH_FAULT_SENSOR_SHORT;
    case BREATH_NTC_FAULT_READ_ERROR:
    case BREATH_NTC_FAULT_CALIBRATION_ERROR:
    case BREATH_NTC_FAULT_CONVERSION_ERROR:
        return BREATH_FAULT_SENSOR_ADC;
    case BREATH_NTC_FAULT_NONE:
    default:
        return BREATH_FAULT_CODE_NONE;
    }
}

/** Returns the inhibit code that a latched fault presents. */
static breath_inhibit_code_t fault_inhibit(breath_fault_code_t fault)
{
    switch (fault) {
    case BREATH_FAULT_DRIVER:
    case BREATH_FAULT_OWNER:
        return BREATH_INHIBIT_CODE_TIMER;
    case BREATH_FAULT_CUTOFF:
    case BREATH_FAULT_OVERTEMP:
    case BREATH_FAULT_SENSOR_OPEN:
    case BREATH_FAULT_SENSOR_SHORT:
    case BREATH_FAULT_SENSOR_ADC:
    case BREATH_FAULT_STALE:
    default:
        return BREATH_INHIBIT_CODE_SENSOR;
    }
}

/** Sets one inhibit code. The first code of the pass is kept. */
static void inhibit_set(breath_safety_out_t *out, breath_inhibit_code_t code)
{
    out->inhibit = true;
    if (out->inhibit_code == BREATH_INHIBIT_CODE_NONE) {
        out->inhibit_code = code;
    }
}

/** Latches one fault. A latch that is already set keeps its first cause. */
static void latch(breath_safety_state_t *state, breath_fault_code_t fault, breath_safety_out_t *out)
{
    if (state->latched) {
        return;
    }
    state->latched = true;
    state->fault = fault;
    out->latch_new = true;
}

/** Result of the retained sample checks of one channel. */
typedef struct {
    bool usable;      /**< The value is valid, calibrated, fresh, fault-free, and inside the table. */
    bool faulty;      /**< A fault-worthy defect exists. */
    bool cold_bound;  /**< The value is at the cold table end: inhibit only, no latch. */
    breath_fault_code_t code; /**< Fault code of the first defect. */
} channel_check_t;

/** Runs the retained sample checks of one channel. */
static channel_check_t check_channel(const breath_sensor_view_t *view)
{
    channel_check_t result = {0}; /* Result under construction. */

    if (view == NULL) {
        result.cold_bound = true; /* No value: inhibit sensor without a new latch. */
        return result;
    }
    result.code = fault_of_sensor(view);
    if (result.code != BREATH_FAULT_CODE_NONE) {
        result.faulty = true;
        return result;
    }
    if (view->age_ms >= SAFETY_SAMPLE_MAX_AGE_MS) {
        result.faulty = true;
        result.code = BREATH_FAULT_STALE;
        return result;
    }
    if (!view->valid || !view->calibrated_valid || !isfinite(view->c) || !isfinite(view->guard_c) ||
        !isfinite(view->raw_c)) {
        result.faulty = true;
        result.code = BREATH_FAULT_SENSOR_ADC;
        return result;
    }
    switch (view->table_range) {
    case BREATH_TABLE_WITHIN:
        result.usable = true;
        break;
    case BREATH_TABLE_COLD_BOUND:
        result.cold_bound = true;
        break;
    case BREATH_TABLE_HOT_BOUND:
    case BREATH_TABLE_UNKNOWN:
    default:
        result.faulty = true;
        result.code = BREATH_FAULT_SENSOR_ADC;
        break;
    }
    return result;
}

void breath_safety_init(breath_safety_state_t *state, breath_safety_out_t *out)
{
    if (state != NULL) {
        *state = (breath_safety_state_t){0};
        state->fault = BREATH_FAULT_CODE_NONE;
        state->inhibit = BREATH_INHIBIT_CODE_NOT_READY;
    }
    if (out != NULL) {
        *out = (breath_safety_out_t){0};
        out->inhibit = true;
        out->inhibit_code = BREATH_INHIBIT_CODE_NOT_READY;
        out->heat_allowed = false;
        out->fault = BREATH_FAULT_CODE_NONE;
    }
}

void breath_safety_step_ex(breath_safety_state_t *state, const breath_safety_inputs_t *in, uint64_t now_us,
                           breath_safety_out_t *out)
{
    const breath_sensor_view_t *chamber = in != NULL ? in->chamber : NULL; /* Chamber view. */
    const breath_sensor_view_t *element = in != NULL ? in->element : NULL; /* Element view. */
    const breath_printer_view_t *printer = in != NULL ? in->printer : NULL; /* Printer view. */
    bool enabled = in != NULL && in->enabled;   /* A disabled unit never latches a sensor fault. */
    bool strap_ok = in == NULL || in->strap_ok; /* Strap default when no inputs are passed. */
    bool driver_ok = in == NULL || in->driver_ok; /* Driver default. */
    bool owner_ok = in == NULL || in->owner_ok; /* Owner default. */
    bool ota_active = in != NULL && in->ota_active; /* OTA admission state. */
    channel_check_t chamber_check; /* Retained sample checks of the chamber. */
    channel_check_t element_check; /* Retained sample checks of the element. */

    (void)now_us; /* The retained checks use the sample age, not the pass time. */

    if (out == NULL) {
        return;
    }
    *out = (breath_safety_out_t){0};
    out->fault = BREATH_FAULT_CODE_NONE;
    if (state == NULL) {
        out->inhibit = true;
        out->inhibit_code = BREATH_INHIBIT_CODE_NOT_READY;
        return;
    }
    /* A latched fault presents its first cause and refuses heat. It generates no second cause. */
    if (state->latched) {
        out->inhibit = true;
        out->inhibit_code = fault_inhibit(state->fault);
        out->heat_allowed = false;
        out->fault = state->fault;
        state->inhibit = out->inhibit_code;
        return;
    }

    chamber_check = check_channel(chamber);
    element_check = check_channel(element);
    if (chamber_check.faulty || element_check.faulty) {
        inhibit_set(out, BREATH_INHIBIT_CODE_SENSOR);
        if (enabled) {
            latch(state, chamber_check.faulty ? chamber_check.code : element_check.code, out);
        }
    }
    if (chamber_check.cold_bound || element_check.cold_bound) {
        inhibit_set(out, BREATH_INHIBIT_CODE_SENSOR);
    }

    /* Printer holds of contract 2.6. An unbound unit may heat in On and Dry; Auto is held by the policy. */
    if (printer != NULL && printer->bound) {
        if (!printer->live) {
            inhibit_set(out, printer->bed.state == BREATH_FIELD_STALE ? BREATH_INHIBIT_CODE_STALE
                                                                      : BREATH_INHIBIT_CODE_LINK);
        } else if (printer->paused) {
            inhibit_set(out, BREATH_INHIBIT_CODE_PAUSE);
        } else if (printer->error) {
            inhibit_set(out, BREATH_INHIBIT_CODE_ERROR);
        }
    }
    if (!strap_ok) {
        inhibit_set(out, BREATH_INHIBIT_CODE_STRAP);
    }
    if (ota_active) {
        inhibit_set(out, BREATH_INHIBIT_CODE_UPDATE);
    }
    /* Output readiness is not an operator choice: a missing owner or driver latches even while disabled. */
    if (!owner_ok) {
        latch(state, BREATH_FAULT_OWNER, out);
    }
    if (!driver_ok) {
        latch(state, BREATH_FAULT_DRIVER, out);
    }
    if (state->latched) {
        out->inhibit = true;
        out->inhibit_code = fault_inhibit(state->fault);
        out->heat_allowed = false;
        out->fault = state->fault;
        state->inhibit = out->inhibit_code;
        return;
    }

    out->heat_allowed = !out->inhibit && chamber_check.usable && element_check.usable;
    if (!out->inhibit) {
        out->inhibit_code = BREATH_INHIBIT_CODE_NONE;
    }
    state->inhibit = out->inhibit_code;
}

void breath_safety_clear(breath_safety_state_t *state)
{
    if (state != NULL) {
        state->latched = false;
        state->fault = BREATH_FAULT_CODE_NONE;
        state->inhibit = BREATH_INHIBIT_CODE_NONE;
    }
}
