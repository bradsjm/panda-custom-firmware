/**
 * Pure thermostat of the Breath heater (system contract 2.5). It keeps the one-second chamber means, the chamber
 * slope, the predicted overshoot, the 2 C on band, the 2 s minimum off interval, and the 74/68 C element foldback.
 * Owner: Breath product, Slice C. Contract: system contract 2.5, 3 "Element foldback", and 10.2.
 */
#include "breath_thermostat.h"

/** Clamps one value to a low and a high bound. */
static double clampd(double v, double lo, double hi)
{
    if (v < lo) {
        return lo;
    }
    return v > hi ? hi : v;
}

void breath_thermostat_init(breath_thermostat_state_t *state, breath_thermostat_out_t *out)
{
    if (state != NULL) {
        *state = (breath_thermostat_state_t){0};
    }
    if (out != NULL) {
        *out = (breath_thermostat_out_t){0};
    }
}

/** Adds one chamber sample to the current one-second mean. */
static void accumulate_mean(breath_thermostat_state_t *state, double chamber_c, uint64_t now_us)
{
    if (state->last_mean_us == 0u) {
        state->last_mean_us = now_us;
    }
    state->mean_sum_c += chamber_c;
    state->mean_count++;
}

/** Closes the current one-second mean when its period elapsed. */
static void close_mean(breath_thermostat_state_t *state, uint64_t now_us)
{
    if (state->mean_count == 0u || now_us - state->last_mean_us < 1000000u) {
        return;
    }
    state->means[state->mean_head].valid = true;
    state->means[state->mean_head].c = state->mean_sum_c / (double)state->mean_count;
    state->mean_head = (uint8_t)((state->mean_head + 1u) % BREATH_THERMOSTAT_SLOPE_POINTS);
    state->mean_sum_c = 0.0;
    state->mean_count = 0u;
    state->last_mean_us = now_us;
}

/** Returns the chamber slope from the newest and oldest of the stored one-second means. */
static bool chamber_slope(const breath_thermostat_state_t *state, double *slope)
{
    uint8_t newest = (uint8_t)((state->mean_head + BREATH_THERMOSTAT_SLOPE_POINTS - 1u) %
                               BREATH_THERMOSTAT_SLOPE_POINTS);
    uint8_t oldest = newest; /* Oldest valid mean among the last ten. */
    unsigned n = 1;          /* Number of valid means. */
    uint8_t i;

    if (!state->means[newest].valid) {
        return false;
    }
    for (i = 1; i < BREATH_THERMOSTAT_SLOPE_POINTS; i++) {
        uint8_t idx = (uint8_t)((newest + BREATH_THERMOSTAT_SLOPE_POINTS - i) %
                                BREATH_THERMOSTAT_SLOPE_POINTS);

        if (state->means[idx].valid) {
            oldest = idx;
            n++;
        }
    }
    if (n < 2u) {
        return false;
    }
    *slope = (state->means[newest].c - state->means[oldest].c) / (double)(n - 1u);
    return true;
}

void breath_thermostat_step(breath_thermostat_state_t *state, int16_t target_c, bool demand_heat,
                            const breath_sensor_view_t *chamber, const breath_sensor_view_t *element,
                            uint64_t now_us, breath_thermostat_out_t *out)
{
    bool chamber_ok;    /* Chamber value usable for regulation. */
    bool element_ok;    /* Element value usable for foldback. */
    bool foldback;      /* Element at or above the off limit. */
    bool at_target;     /* Predicted temperature reached the target. */
    bool may_start;     /* The minimum off interval elapsed. */

    if (out == NULL) {
        return;
    }
    *out = (breath_thermostat_out_t){0};
    if (state == NULL) {
        return;
    }
    chamber_ok = chamber != NULL && chamber->valid && chamber->calibrated_valid && chamber->age_ms < 100u;
    element_ok = element != NULL && element->valid && element->calibrated_valid && element->age_ms < 100u;
    if (!chamber_ok) {
        state->heat_on = false;
        return;
    }
    accumulate_mean(state, chamber->c, now_us);
    close_mean(state, now_us);
    if (chamber_slope(state, &out->slope_c_s)) {
        out->have_slope = true;
    }
    out->predicted_c = chamber->c + clampd(BREATH_THERMOSTAT_HORIZON_S * (out->have_slope ? out->slope_c_s : 0.0),
                                           0.0, BREATH_THERMOSTAT_ALLOWANCE_C);
    out->have_predicted = true;
    at_target = target_c > 0 && out->predicted_c >= (double)target_c;
    out->at_target = at_target;
    foldback = element_ok && element->guard_c >= BREATH_ELEMENT_FOLDBACK_OFF_C;
    out->foldback = foldback;
    if (!demand_heat || target_c <= 0 || foldback || !element_ok ||
        (element_ok && element->guard_c >= BREATH_ELEMENT_FOLDBACK_ON_C)) {
        if (state->heat_on) {
            state->last_off_us = now_us;
        }
        state->heat_on = false;
        return;
    }
    may_start = !state->heat_on &&
                (state->last_off_us == 0u || now_us - state->last_off_us >= BREATH_THERMOSTAT_MIN_OFF_US);
    if (state->heat_on) {
        if (at_target || chamber->c >= (double)target_c) {
            state->heat_on = false;
            state->last_off_us = now_us;
        }
    } else if (may_start && !at_target && chamber->c <= (double)target_c - BREATH_THERMOSTAT_ON_BELOW_C) {
        state->heat_on = true;
    }
    out->heat_request = state->heat_on;
}
