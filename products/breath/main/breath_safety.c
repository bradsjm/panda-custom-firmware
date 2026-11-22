/**
 * Pure safety detectors of the Breath heater (system contract 3). One pass evaluates the cutoffs, sensor faults,
 * staleness, foldback, failed heater, not-warming, and welded suspicion; a latch always refuses heat and asks for
 * safety airflow. Owner: Breath product, Slice C. Contract: system contract 3 and 10.2.
 */
#include "breath_safety.h"

#include <math.h>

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

/** Returns true when a fault asks for safety airflow. */
static bool fault_needs_airflow(breath_fault_code_t fault)
{
    return fault == BREATH_FAULT_CUTOFF || fault == BREATH_FAULT_OVERTEMP || fault == BREATH_FAULT_WELDED ||
           fault == BREATH_FAULT_FAILED_HEATER || fault == BREATH_FAULT_NOT_WARMING;
}

/** Latches one fault in the state and records it in the decision. */
static void latch(breath_safety_state_t *state, breath_fault_code_t fault, breath_safety_out_t *out)
{
    if (!state->latched) {
        state->latched = true;
        state->fault = fault;
        out->latch_new = true;
    }
}

/** Returns the inhibit code that a latched fault presents. */
static breath_inhibit_code_t fault_inhibit(breath_fault_code_t fault)
{
    switch (fault) {
    case BREATH_FAULT_CUTOFF:
    case BREATH_FAULT_OVERTEMP:
    case BREATH_FAULT_SENSOR_OPEN:
    case BREATH_FAULT_SENSOR_SHORT:
    case BREATH_FAULT_SENSOR_ADC:
    case BREATH_FAULT_STALE:
        return BREATH_INHIBIT_CODE_SENSOR;
    case BREATH_FAULT_DRIVER:
    case BREATH_FAULT_OWNER:
        return BREATH_INHIBIT_CODE_TIMER;
    default:
        return BREATH_INHIBIT_CODE_SENSOR;
    }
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

void breath_safety_step(breath_safety_state_t *state, const breath_sensor_view_t *chamber,
                        const breath_sensor_view_t *element, const breath_printer_view_t *printer,
                        bool heater_commanded, bool blower_commanded, uint64_t now_us, breath_safety_out_t *out)
{
    bool chamber_ok;      /* Chamber passes the retained sample checks. */
    bool element_ok;      /* Element passes the retained sample checks. */
    bool operating;       /* A heat or airflow action was active this pass. */
    bool foldback;        /* Element above its limit. */
    double rise;          /* Element rise of one detector window. */

    if (out == NULL) {
        return;
    }
    *out = (breath_safety_out_t){0};
    if (state == NULL) {
        return;
    }
    out->fault = state->fault;
    operating = heater_commanded || blower_commanded;
    chamber_ok = chamber != NULL && chamber->valid && chamber->calibrated_valid && chamber->age_ms < 100u &&
                 chamber->fault == BREATH_NTC_FAULT_NONE;
    element_ok = element != NULL && element->valid && element->calibrated_valid && element->age_ms < 100u &&
                 element->fault == BREATH_NTC_FAULT_NONE;

    /* Heater-on accumulation and the failed-heater test of contract 3.2. */
    if (heater_commanded) {
        if (state->on_since_us == 0u) {
            state->on_since_us = now_us;
            if (element_ok && element->guard_c <= BREATH_FAILED_HEATER_COOL_C && state->accumulated_on_us == 0u) {
                state->element_start_c = element->guard_c;
            }
        } else {
            state->accumulated_on_us += now_us - state->on_since_us;
            state->on_since_us = now_us;
        }
    } else if (state->accumulated_on_us > 0u) {
        if (state->on_since_us != 0u) {
            state->accumulated_on_us += now_us - state->on_since_us;
            state->on_since_us = 0u;
        }
        if (state->accumulated_on_us >= BREATH_FAILED_HEATER_ON_US && element_ok &&
            element->guard_c - state->element_start_c < BREATH_FAILED_HEATER_RISE_C) {
            out->evidence.failed_heater = true;
            out->evidence.element_rise_c = element->guard_c - state->element_start_c;
            out->evidence.element_rise_valid = true;
            out->evidence.heater_on_us = state->accumulated_on_us;
            latch(state, BREATH_FAULT_FAILED_HEATER, out);
        }
        state->accumulated_on_us = 0u;
        state->element_start_c = 0.0;
        state->on_since_us = 0u;
    }

    /* Raw sensor faults: inhibit always, latch when an action ran. */
    if (chamber != NULL) {
        breath_fault_code_t f = fault_of_sensor(chamber); /* Chamber conversion fault. */
        if (f != BREATH_FAULT_CODE_NONE) {
            out->inhibit = true;
            out->inhibit_code = BREATH_INHIBIT_CODE_SENSOR;
            if (operating || state->latched) {
                latch(state, f, out);
            }
        }
    }
    if (element != NULL) {
        breath_fault_code_t f = fault_of_sensor(element); /* Element conversion fault. */
        if (f != BREATH_FAULT_CODE_NONE) {
            out->inhibit = true;
            out->inhibit_code = BREATH_INHIBIT_CODE_SENSOR;
            if (operating || state->latched) {
                latch(state, f, out);
            }
        }
    }
    if (chamber != NULL && chamber->age_ms >= 100u) {
        latch(state, BREATH_FAULT_STALE, out);
    }
    if (element != NULL && element->age_ms >= 100u) {
        latch(state, BREATH_FAULT_STALE, out);
    }
    if (chamber != NULL && chamber->table_range == BREATH_TABLE_HOT_BOUND) {
        latch(state, BREATH_FAULT_CUTOFF, out);
    } else if (chamber != NULL && chamber->table_range == BREATH_TABLE_COLD_BOUND) {
        out->inhibit = true;
        out->inhibit_code = BREATH_INHIBIT_CODE_SENSOR;
    }
    if (element != NULL && element->table_range == BREATH_TABLE_HOT_BOUND) {
        latch(state, BREATH_FAULT_CUTOFF, out);
    } else if (element != NULL && element->table_range == BREATH_TABLE_COLD_BOUND) {
        out->inhibit = true;
        out->inhibit_code = BREATH_INHIBIT_CODE_SENSOR;
    }
    if ((chamber_ok && chamber->guard_c >= BREATH_HEATER_CUTOFF_C) ||
        (element_ok && element->guard_c >= BREATH_HEATER_CUTOFF_C)) {
        latch(state, BREATH_FAULT_CUTOFF, out);
    }
    if (chamber_ok && chamber->guard_c >= BREATH_CHAMBER_LIMIT_C) {
        latch(state, BREATH_FAULT_OVERTEMP, out);
    }
    foldback = element_ok && element->guard_c >= BREATH_ELEMENT_FOLDBACK_OFF_C;
    if (foldback) {
        out->inhibit = true;
        out->inhibit_code = BREATH_INHIBIT_CODE_FOLDBACK;
    }

    /* Not-warming: the frozen state has one timestamp, so the 600 s persistent-deficit branch is the usable form. */
    if (heater_commanded && !state->latched && chamber_ok) {
        bool deficit = element_ok && element->guard_c - chamber->guard_c >= BREATH_NOT_WARMING_DEFICIT_C;
        if (deficit && state->element_start_c == 0.0) {
            state->heater_off_us = now_us;
            state->element_start_c = chamber->guard_c;
        } else if (deficit && now_us - state->heater_off_us >= BREATH_NOT_WARMING_DEFICIT_US) {
            out->evidence.chamber_rise_c = chamber->guard_c - state->element_start_c;
            out->evidence.chamber_rise_valid = true;
            if (out->evidence.chamber_rise_c < BREATH_NOT_WARMING_RISE_C) {
                out->evidence.not_warming = true;
                latch(state, BREATH_FAULT_NOT_WARMING, out);
            }
        }
    }

    /* Welded relay: grace after the heater-off transition, then a 10 s rise window. */
    if (!heater_commanded && chamber_ok && element_ok) {
        uint64_t anchor = state->heater_off_us; /* Grace anchor: last heater-off or boot. */
        uint64_t grace_end = anchor + BREATH_WELDED_GRACE_US;

        if (now_us >= grace_end) {
            if (state->element_start_c == 0.0) {
                state->on_since_us = now_us;
                state->element_start_c = element->guard_c;
            } else if (now_us - state->on_since_us >= BREATH_WELDED_WINDOW_US) {
                rise = element->guard_c - state->element_start_c;
                out->evidence.welded_rise_c = rise;
                out->evidence.welded_delta_c = element->guard_c - chamber->guard_c;
                out->evidence.welded_valid = true;
                if (rise >= BREATH_WELDED_RISE_C &&
                    out->evidence.welded_delta_c >= BREATH_WELDED_DELTA_C) {
                    out->evidence.welded = true;
                    latch(state, BREATH_FAULT_WELDED, out);
                }
                state->on_since_us = now_us;
                state->element_start_c = element->guard_c;
            }
        }
    }

    /* Fault-clear cool window tracking. */
    if (chamber_ok && element_ok && chamber->guard_c <= BREATH_COOLDOWN_END_C &&
        element->guard_c <= BREATH_COOLDOWN_END_C) {
        if (state->cool_since_us == 0u) {
            state->cool_since_us = now_us;
        }
    } else {
        state->cool_since_us = 0u;
    }

    if (state->latched) {
        out->inhibit = true;
        out->inhibit_code = fault_inhibit(state->fault);
        out->heat_allowed = false;
        out->blower_required = fault_needs_airflow(state->fault);
        out->fault = state->fault;
    } else {
        if (printer != NULL) {
            if (!printer->bound) {
                /* An unbound unit may heat in On and Dry. Auto is held by the policy. */
            } else if (!printer->live) {
                out->inhibit = true;
                out->inhibit_code = printer->bed.state == BREATH_FIELD_STALE ? BREATH_INHIBIT_CODE_STALE
                                                                             : BREATH_INHIBIT_CODE_LINK;
            } else if (printer->paused) {
                out->inhibit = true;
                out->inhibit_code = BREATH_INHIBIT_CODE_PAUSE;
            } else if (printer->error) {
                out->inhibit = true;
                out->inhibit_code = BREATH_INHIBIT_CODE_ERROR;
            }
        }
        out->heat_allowed = !out->inhibit && element_ok && chamber_ok && !foldback;
        out->blower_required = false;
    }
    if (!out->inhibit) {
        out->inhibit_code = BREATH_INHIBIT_CODE_NONE;
    }
    state->inhibit = out->inhibit_code;
}

bool breath_safety_clear_ready(const breath_safety_state_t *state, const breath_sensor_view_t *chamber,
                               const breath_sensor_view_t *element, uint64_t now_us)
{
    if (state == NULL || !state->latched || state->cool_since_us == 0u) {
        return false;
    }
    if (chamber == NULL || element == NULL || !chamber->valid || !element->valid ||
        chamber->age_ms >= 100u || element->age_ms >= 100u ||
        chamber->guard_c > BREATH_COOLDOWN_END_C || element->guard_c > BREATH_COOLDOWN_END_C) {
        return false;
    }
    if (fabs(chamber->guard_c) > 1000.0 || fabs(element->guard_c) > 1000.0) {
        return false;
    }
    return now_us - state->cool_since_us >= BREATH_FAULT_CLEAR_COOL_US;
}

void breath_safety_clear(breath_safety_state_t *state)
{
    if (state != NULL) {
        state->latched = false;
        state->fault = BREATH_FAULT_CODE_NONE;
        state->inhibit = BREATH_INHIBIT_CODE_NONE;
        state->accumulated_on_us = 0u;
        state->on_since_us = 0u;
        state->element_start_c = 0.0;
        state->cool_since_us = 0u;
    }
}
