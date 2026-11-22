/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure probe logic of the Panda Breath. It owns the zero-cross statistics, the strap classification, the raw
 * thermistor fault ladder, the divider conversion, and the DragonBreath table estimate. It calls no ESP-IDF
 * function and no driver, so the host suite exercises the same code that the firmware links.
 * Owner: Breath product. Contract: contract.md sections 6.4, 7.1, and 8.
 */
#include "breath_probe_logic.h"

#include <math.h>
#include <string.h>

/*
 * Resistance-to-temperature table, copied verbatim from the pinned DragonBreath source
 * (components/pb_ntc/pb_ntc.c, revision e42fdc39530359eb2261e81b2d325c2857ba825b, release 1.1.19-r12):
 * https://github.com/fbriceno97/DragonBreath/blob/e42fdc39530359eb2261e81b2d325c2857ba825b/components/pb_ntc/pb_ntc.c
 * Index i is temperature (BREATH_NTC_TABLE_MIN_C + i) degrees C. Values are kOhm and decrease with temperature.
 * The table is the only conversion model; no beta value is invented.
 */
static const double k_ntc_table_kohm[BREATH_NTC_TABLE_COUNT] = {
    198.7, 189.4, 180.7, 172.4, 164.5, 157.0, 149.9, 143.2, 136.8, 130.7, /* 12-21 */
    124.9, 119.4, 114.2, 109.2, 104.5, 100.0,  95.7,  91.6,  87.8,  84.1, /* 22-31 */
     80.6,  77.2,  74.0,  70.9,  68.0,  65.3,  62.6,  60.1,  57.7,  55.4, /* 32-41 */
     53.2,  51.1,  49.1,  47.2,  45.3,  43.6,  41.9,  40.3,  38.8,  37.3, /* 42-51 */
     35.9,  34.5,  33.2,  32.0,  30.8,  29.7,  28.6,  27.6,  26.6,  25.6, /* 52-61 */
     24.7,  23.8,  23.0,  22.2,  21.4,  20.6,  19.9,  19.2,  18.6,  17.9, /* 62-71 */
     17.3,  16.7,  16.2,  15.6,  15.1,  14.6,  14.1,  13.6,  13.2,  12.8, /* 72-81 */
     12.4,  12.0,  11.6,  11.2,  10.9,  10.5,  10.2,   9.9,   9.6,   9.3, /* 82-91 */
      9.0,   8.7,   8.4,   8.2,   7.9,   7.7,   7.4,   7.2,   7.0,   6.8, /* 92-101 */
      6.6,   6.4,   6.2,   6.0,   5.9,   5.7,   5.5,   5.4,   5.2,   5.1, /* 102-111 */
      4.9,   4.8,   4.7,   4.5,   4.4,   4.3,   4.2,   4.1,   3.9,   3.8, /* 112-121 */
      3.7,   3.6,   3.5,   3.4                                         /* 122-125 */
};

/** Increments a saturated counter. Returns true when the counter saturated. */
static bool sat_increment(uint32_t *value)
{
    if (*value == UINT32_MAX) {
        return true;
    }
    (*value)++;
    return false;
}

void breath_zc_init(breath_zc_accum_t *state)
{
    if (state != NULL) {
        memset(state, 0, sizeof(*state));
    }
}

void breath_zc_feed(breath_zc_accum_t *state, uint64_t edge_us)
{
    uint64_t raw_period;      /* Interval from the last raw edge. */
    uint64_t accepted_period; /* Interval from the last accepted edge. */

    if (state == NULL) {
        return;
    }
    if (!state->have_raw_edge) {
        /* The first edge establishes the reference and creates no period. */
        state->have_raw_edge = true;
        state->last_raw_us = edge_us;
        state->have_accepted_edge = true;
        state->last_accepted_us = edge_us;
        state->counter_overflow |= sat_increment(&state->raw_edges);
        state->counter_overflow |= sat_increment(&state->accepted_edges);
        return;
    }
    raw_period = edge_us >= state->last_raw_us ? edge_us - state->last_raw_us : 0u;
    if (edge_us >= state->last_raw_us) {
        state->last_raw_us = edge_us;
    }
    state->counter_overflow |= sat_increment(&state->raw_edges);
    if (state->raw_periods != UINT32_MAX) {
        if (state->raw_periods == 0u) {
            state->raw_min_us = raw_period;
            state->raw_max_us = raw_period;
        } else {
            if (raw_period < state->raw_min_us) {
                state->raw_min_us = raw_period;
            }
            if (raw_period > state->raw_max_us) {
                state->raw_max_us = raw_period;
            }
        }
        state->raw_sum_us += raw_period;
        state->raw_periods++;
    } else {
        state->counter_overflow = true;
    }
    if (raw_period < BREATH_ZC_REJECT_BELOW_US) {
        /* Bounce: keep the last accepted edge, so the next accepted interval keeps the phase. */
        state->counter_overflow |= sat_increment(&state->rejected_close_edges);
        return;
    }
    accepted_period = edge_us >= state->last_accepted_us ? edge_us - state->last_accepted_us : 0u;
    if (edge_us >= state->last_accepted_us) {
        state->last_accepted_us = edge_us;
    }
    state->counter_overflow |= sat_increment(&state->accepted_edges);
    if (state->accepted_periods != UINT32_MAX) {
        if (state->accepted_periods == 0u) {
            state->accepted_min_us = accepted_period;
            state->accepted_max_us = accepted_period;
        } else {
            if (accepted_period < state->accepted_min_us) {
                state->accepted_min_us = accepted_period;
            }
            if (accepted_period > state->accepted_max_us) {
                state->accepted_max_us = accepted_period;
            }
        }
        state->accepted_sum_us += accepted_period;
        state->accepted_periods++;
    } else {
        state->counter_overflow = true;
    }
}

void breath_zc_snapshot(const breath_zc_accum_t *state, uint64_t now_us, breath_zc_snapshot_t *out)
{
    (void)now_us; /* Ages are computed by the renderer from the retained timestamps. */

    if (state == NULL || out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->raw_edges = state->raw_edges;
    out->raw_periods = state->raw_periods;
    out->accepted_edges = state->accepted_edges;
    out->accepted_periods = state->accepted_periods;
    out->rejected_close_edges = state->rejected_close_edges;
    out->counter_overflow = state->counter_overflow;
    out->have_last_edge = state->have_raw_edge;
    out->last_edge_us = state->last_raw_us;
    if (state->raw_periods != 0u) {
        out->raw_have_period = true;
        out->raw_min_period_us = state->raw_min_us;
        out->raw_max_period_us = state->raw_max_us;
        out->raw_mean_period_us = (double)state->raw_sum_us / (double)state->raw_periods;
        if (out->raw_mean_period_us > 0.0) {
            out->raw_edge_frequency_hz = 1000000.0 / out->raw_mean_period_us;
        }
    }
    if (state->accepted_periods != 0u) {
        out->accepted_have_period = true;
        out->accepted_min_period_us = state->accepted_min_us;
        out->accepted_max_period_us = state->accepted_max_us;
        out->accepted_mean_period_us = (double)state->accepted_sum_us / (double)state->accepted_periods;
        if (out->accepted_mean_period_us > 0.0) {
            out->accepted_edge_frequency_hz = 1000000.0 / out->accepted_mean_period_us;
            out->have_mains_frequency = true;
            out->mains_frequency_hz = out->accepted_edge_frequency_hz / 2.0;
        }
    }
}

breath_strap_class_t breath_strap_classify(const uint8_t up[BREATH_STRAP_SAMPLES],
                                           const uint8_t down[BREATH_STRAP_SAMPLES])
{
    bool up_low = false;      /* Every pull-up sample is 0. */
    bool up_high = false;     /* Every pull-up sample is 1. */
    bool down_low = false;    /* Every pull-down sample is 0. */
    bool down_high = false;   /* Every pull-down sample is 1. */

    if (up == NULL || down == NULL) {
        return BREATH_STRAP_UNSTABLE;
    }
    up_low = up[0] == 0u && up[1] == 0u && up[2] == 0u;
    up_high = up[0] == 1u && up[1] == 1u && up[2] == 1u;
    down_low = down[0] == 0u && down[1] == 0u && down[2] == 0u;
    down_high = down[0] == 1u && down[1] == 1u && down[2] == 1u;
    if (up_low && down_low) {
        return BREATH_STRAP_LOW;
    }
    if (up_high && down_high) {
        return BREATH_STRAP_HIGH;
    }
    if (up_high && down_low) {
        return BREATH_STRAP_FLOATING;
    }
    return BREATH_STRAP_UNSTABLE;
}

breath_ntc_fault_t breath_ntc_classify_raw(uint16_t raw)
{
    if (raw > (uint16_t)BREATH_NTC_RAW_OPEN_ABOVE) {
        return BREATH_NTC_FAULT_OPEN;
    }
    if (raw <= (uint16_t)BREATH_NTC_RAW_SHORT_AT_OR_BELOW) {
        return BREATH_NTC_FAULT_SHORT;
    }
    return BREATH_NTC_FAULT_NONE;
}

bool breath_ntc_resistance_ohm(uint32_t mv, uint32_t supply_mv, uint32_t reference_ohm, double *out_ohm)
{
    double denominator; /* Supply minus the measured voltage. */
    double resistance;  /* Divider result under construction. */

    if (out_ohm == NULL) {
        return false;
    }
    *out_ohm = 0.0;
    if (supply_mv == 0u || reference_ohm == 0u || mv > supply_mv) {
        return false;
    }
    denominator = (double)supply_mv - (double)mv;
    if (!(denominator > 0.0)) {
        return false;
    }
    resistance = (double)reference_ohm * (double)mv / denominator;
    if (!isfinite(resistance) || resistance < 0.0) {
        return false;
    }
    *out_ohm = resistance;
    return true;
}

bool breath_ntc_temperature_c(double resistance_ohm, double *out_c, breath_table_range_t *out_range)
{
    double r_kohm; /* Resistance in the table unit. */
    int i;         /* Table index. */

    if (out_c == NULL || out_range == NULL) {
        return false;
    }
    *out_c = 0.0;
    *out_range = BREATH_TABLE_UNKNOWN;
    if (!isfinite(resistance_ohm) || resistance_ohm < 0.0) {
        return false;
    }
    r_kohm = resistance_ohm / 1000.0;
    if (r_kohm >= k_ntc_table_kohm[0]) {
        *out_c = (double)BREATH_NTC_TABLE_MIN_C;
        *out_range = BREATH_TABLE_COLD_BOUND;
        return true;
    }
    if (r_kohm <= k_ntc_table_kohm[BREATH_NTC_TABLE_COUNT - 1]) {
        *out_c = (double)BREATH_NTC_TABLE_MAX_C;
        *out_range = BREATH_TABLE_HOT_BOUND;
        return true;
    }
    for (i = 0; i < BREATH_NTC_TABLE_COUNT - 1; i++) {
        double high = k_ntc_table_kohm[i];     /* Higher resistance and lower temperature. */
        double low = k_ntc_table_kohm[i + 1];  /* Lower resistance and higher temperature. */

        if (r_kohm <= high && r_kohm >= low) {
            double fraction = (high - r_kohm) / (high - low); /* 0 at high, 1 at low. */

            *out_c = (double)(BREATH_NTC_TABLE_MIN_C + i) + fraction;
            *out_range = BREATH_TABLE_WITHIN;
            return true;
        }
    }
    return false;
}

void breath_ntc_convert(const breath_adc_input_t *input, breath_ntc_sample_t *out)
{
    double resistance_33000; /* Result with the 33 kOhm reference. */
    double resistance_82000; /* Result with the 82 kOhm reference. */
    double temperature_33000; /* Estimate with the 33 kOhm reference. */
    double temperature_82000; /* Estimate with the 82 kOhm reference. */
    breath_table_range_t range_33000; /* Range of the 33 kOhm estimate. */
    breath_table_range_t range_82000; /* Range of the 82 kOhm estimate. */

    if (input == NULL || out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->channel = input->channel;
    out->gpio = input->gpio;
    out->role = input->channel == (uint8_t)BREATH_ADC_CHANNEL_ELEMENT ? BREATH_ADC_ROLE_ELEMENT
                                                                       : BREATH_ADC_ROLE_CHAMBER;
    out->read_ok = input->read_ok;
    out->calibration_ok = input->calibration_ok;
    out->raw_valid = input->raw_valid;
    out->raw = input->raw;
    out->mv_valid = input->mv_valid;
    out->mv = input->mv;
    out->sample_us = input->sample_us;
    out->table_range = BREATH_TABLE_UNKNOWN;
    if (!input->read_ok) {
        out->fault = BREATH_NTC_FAULT_READ_ERROR;
        return;
    }
    if (!input->calibration_ok) {
        out->fault = BREATH_NTC_FAULT_CALIBRATION_ERROR;
        return;
    }
    if (!input->raw_valid || !input->mv_valid) {
        out->fault = BREATH_NTC_FAULT_READ_ERROR;
        return;
    }
    out->fault = breath_ntc_classify_raw(input->raw);
    if (out->fault != BREATH_NTC_FAULT_NONE) {
        return;
    }
    if (!breath_ntc_resistance_ohm(input->mv, BREATH_ADC_SUPPLY_MV, BREATH_NTC_REF_HIGH_OHM, &resistance_33000) ||
        !breath_ntc_resistance_ohm(input->mv, BREATH_ADC_SUPPLY_MV, BREATH_NTC_REF_LOW_OHM, &resistance_82000)) {
        out->fault = BREATH_NTC_FAULT_CONVERSION_ERROR;
        return;
    }
    out->resistance_33000_ok = true;
    out->resistance_33000_ohm = resistance_33000;
    out->resistance_82000_ok = true;
    out->resistance_82000_ohm = resistance_82000;
    if (!breath_ntc_temperature_c(resistance_33000, &temperature_33000, &range_33000) ||
        !breath_ntc_temperature_c(resistance_82000, &temperature_82000, &range_82000)) {
        out->fault = BREATH_NTC_FAULT_CONVERSION_ERROR;
        return;
    }
    out->temperature_33000_ok = true;
    out->temperature_33000_c = temperature_33000;
    out->temperature_82000_ok = true;
    out->temperature_82000_c = temperature_82000;
    /* A known strap selects its own reference (observed 2026-11-21: the 82 kOhm estimate read 27 C in 22.7 C room air,
     * the 33 kOhm one 49 C). An unknown strap takes the hotter estimate. */
    if (input->reference_ohm == BREATH_NTC_REF_LOW_OHM) {
        out->conservative_ok = true;
        out->conservative_temperature_c = temperature_82000;
        out->table_range = range_82000;
    } else if (input->reference_ohm == BREATH_NTC_REF_HIGH_OHM || temperature_33000 >= temperature_82000) {
        out->conservative_ok = true;
        out->conservative_temperature_c = temperature_33000;
        out->table_range = range_33000;
    } else {
        out->conservative_ok = true;
        out->conservative_temperature_c = temperature_82000;
        out->table_range = range_82000;
    }
}
