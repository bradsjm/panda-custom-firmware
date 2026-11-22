/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure on/off thermostat of the Breath heater (system contract 2.5). It holds the 2 C on band and the 2 s minimum
 * off interval. The bonded thermal cutoff and the self-limiting PTC cover the element, so this unit does not
 * evaluate it or estimate the chamber trend.
 * Owner: Breath product, Slice C. Contract: system contract 2.5 and 10.2.
 */
#include "breath_thermostat.h"

#include <math.h>

/** Largest accepted chamber sample age in milliseconds. At or above this value the value is stale. */
#define THERMOSTAT_SAMPLE_MAX_AGE_MS 100u

void breath_thermostat_init(breath_thermostat_state_t *state, breath_thermostat_out_t *out)
{
    if (state != NULL) {
        *state = (breath_thermostat_state_t){0};
    }
    if (out != NULL) {
        *out = (breath_thermostat_out_t){0};
    }
}

void breath_thermostat_stop(breath_thermostat_state_t *state, uint64_t now_us)
{
    if (state != NULL) {
        state->heat_on = false;
        state->last_off_us = now_us;
    }
}

/** Returns true when the chamber view holds a valid, fresh regulation value. */
static bool chamber_usable(const breath_sensor_view_t *chamber)
{
    return chamber != NULL && chamber->valid && chamber->calibrated_valid &&
           chamber->age_ms < THERMOSTAT_SAMPLE_MAX_AGE_MS && chamber->fault == BREATH_NTC_FAULT_NONE &&
           isfinite(chamber->c);
}

void breath_thermostat_step(breath_thermostat_state_t *state, int16_t target_c, bool demand_heat,
                            const breath_sensor_view_t *chamber, uint64_t now_us, breath_thermostat_out_t *out)
{
    bool off_elapsed; /* The minimum off interval elapsed. */

    if (out == NULL) {
        return;
    }
    *out = (breath_thermostat_out_t){0};
    if (state == NULL) {
        return;
    }
    /* No demand, no target, or no usable chamber releases heat at once; the 2 s dwell does not apply. */
    if (!demand_heat || target_c <= 0 || !chamber_usable(chamber)) {
        if (state->heat_on) {
            state->last_off_us = now_us;
        }
        state->heat_on = false;
        out->heat_request = false;
        return;
    }
    if (state->heat_on) {
        if (chamber->c >= (double)target_c) {
            state->heat_on = false;
            state->last_off_us = now_us;
        }
    } else {
        off_elapsed = state->last_off_us == 0u || now_us - state->last_off_us >= BREATH_THERMOSTAT_MIN_OFF_US;
        if (off_elapsed && chamber->c <= (double)target_c - BREATH_THERMOSTAT_ON_BELOW_C) {
            state->heat_on = true;
        }
    }
    out->heat_request = state->heat_on;
}
