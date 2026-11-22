/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for products/breath/main/breath_probe_logic.c.
 *
 * Contract under test: contract.md sections 6.4, 7.1, and 8. The suite covers zero-cross statistics (empty, one
 * edge, 50/60 Hz-like intervals, bounce, long gaps, counter saturation), every strap class, divider boundaries,
 * table interpolation and bounds, raw open/short thresholds, calibration and conversion faults, and the
 * hotter-of-two-reference element estimate.
 *
 * Defect it detects: an off-by-one or clamp error in the edge statistics, a wrong strap verdict, a divider that
 * divides by zero or accepts mv above the supply, a table index or interpolation error, an open/short threshold
 * shifted by one count, a conversion fault that is reported as success, or a cutoff estimate that follows the
 * strap instead of the hotter 33 kOhm value.
 *
 * Why no stronger test covers it: the hardware cannot be driven from the host. The ADC, the strap pull-ups, and
 * the zero-cross comparator need the board; this suite proves the arithmetic and classification that the adapters
 * feed. Interrupt latency and actual thermistor identity remain hardware checks.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_probe_logic.h"

static int g_checks, g_fail;

#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_NEAR(a, b, eps) do { g_checks++; double _a = (a), _b = (b); \
    if (!(fabs(_a - _b) <= (eps))) { g_fail++; printf("FAIL %s:%d: %s ~= %s (%.9g vs %.9g)\n", \
    __FILE__, __LINE__, #a, #b, _a, _b); } } while (0)
#define RUN(fn) do { int _before = g_fail; fn(); printf("%s %s\n", g_fail == _before ? "ok  " : "FAIL", #fn); } while (0)
#define REPORT() do { printf("%d checks, %d failed\n", g_checks, g_fail); return g_fail ? 1 : 0; } while (0)

/* ---------------------------------------------------------------- zero cross */

static void test_zero_cross_empty_and_first_edge(void)
{
    breath_zc_accum_t state;
    breath_zc_snapshot_t snap;

    breath_zc_init(&state);
    breath_zc_snapshot(&state, 0u, &snap);
    CHECK(snap.raw_edges == 0u && snap.raw_periods == 0u);
    CHECK(snap.accepted_edges == 0u && snap.accepted_periods == 0u);
    CHECK(!snap.raw_have_period && !snap.accepted_have_period);
    CHECK(!snap.have_last_edge && !snap.counter_overflow);
    CHECK(!snap.have_mains_frequency);

    breath_zc_feed(&state, 1000u);
    breath_zc_snapshot(&state, 2000u, &snap);
    CHECK(snap.raw_edges == 1u && snap.raw_periods == 0u);   /* The first edge creates no period. */
    CHECK(snap.accepted_edges == 1u && snap.accepted_periods == 0u);
    CHECK(snap.have_last_edge && snap.last_edge_us == 1000u);
    CHECK(!snap.raw_have_period && !snap.have_mains_frequency);
}

static void test_zero_cross_50hz(void)
{
    breath_zc_accum_t state;
    breath_zc_snapshot_t snap;
    unsigned i;

    breath_zc_init(&state);
    for (i = 0; i <= 5u; i++) {
        breath_zc_feed(&state, (uint64_t)i * 10000u);
    }
    breath_zc_snapshot(&state, 60000u, &snap);
    CHECK(snap.raw_edges == 6u && snap.raw_periods == 5u);
    CHECK(snap.raw_min_period_us == 10000u && snap.raw_max_period_us == 10000u);
    CHECK_NEAR(snap.raw_mean_period_us, 10000.0, 1e-6);
    CHECK_NEAR(snap.raw_edge_frequency_hz, 100.0, 1e-6);
    CHECK(snap.accepted_edges == 6u && snap.accepted_periods == 5u);
    CHECK_NEAR(snap.accepted_mean_period_us, 10000.0, 1e-6);
    CHECK_NEAR(snap.accepted_edge_frequency_hz, 100.0, 1e-6);
    CHECK(snap.have_mains_frequency);
    CHECK_NEAR(snap.mains_frequency_hz, 50.0, 1e-6);
    CHECK(snap.rejected_close_edges == 0u);
    CHECK(!snap.counter_overflow);
}

static void test_zero_cross_60hz(void)
{
    breath_zc_accum_t state;
    breath_zc_snapshot_t snap;
    unsigned i;

    breath_zc_init(&state);
    for (i = 0; i <= 5u; i++) {
        breath_zc_feed(&state, (uint64_t)i * 8333u);
    }
    breath_zc_snapshot(&state, 41665u, &snap);
    CHECK(snap.raw_periods == 5u);
    CHECK_NEAR(snap.raw_mean_period_us, 8333.0, 1e-6);
    CHECK_NEAR(snap.raw_edge_frequency_hz, 1000000.0 / 8333.0, 1e-6);
    CHECK_NEAR(snap.mains_frequency_hz, 60.0, 0.01);
}

static void test_zero_cross_bounce(void)
{
    breath_zc_accum_t state;
    breath_zc_snapshot_t snap;

    breath_zc_init(&state);
    breath_zc_feed(&state, 0u);
    breath_zc_feed(&state, 10000u);
    breath_zc_feed(&state, 10100u); /* Bounce 100 us after the accepted edge. */
    breath_zc_feed(&state, 20000u);
    breath_zc_snapshot(&state, 20000u, &snap);
    CHECK(snap.raw_edges == 4u && snap.raw_periods == 3u);
    CHECK(snap.raw_min_period_us == 100u && snap.raw_max_period_us == 10000u);
    CHECK_NEAR(snap.raw_mean_period_us, (10000.0 + 100.0 + 9900.0) / 3.0, 1e-6);
    CHECK(snap.accepted_edges == 3u && snap.accepted_periods == 2u);
    CHECK(snap.rejected_close_edges == 1u);
    CHECK(snap.accepted_min_period_us == 10000u && snap.accepted_max_period_us == 10000u);
    CHECK_NEAR(snap.accepted_mean_period_us, 10000.0, 1e-6);
}

static void test_zero_cross_long_gap(void)
{
    breath_zc_accum_t state;
    breath_zc_snapshot_t snap;

    breath_zc_init(&state);
    breath_zc_feed(&state, 0u);
    breath_zc_feed(&state, 10000u);
    breath_zc_feed(&state, 200000u); /* A 190 ms mains gap stays in both statistics. */
    breath_zc_snapshot(&state, 200000u, &snap);
    CHECK(snap.raw_periods == 2u && snap.accepted_periods == 2u);
    CHECK(snap.raw_max_period_us == 190000u && snap.accepted_max_period_us == 190000u);
    CHECK_NEAR(snap.raw_mean_period_us, 100000.0, 1e-6);
    CHECK_NEAR(snap.accepted_mean_period_us, 100000.0, 1e-6);
}

static void test_zero_cross_counter_saturation(void)
{
    breath_zc_accum_t state;
    breath_zc_snapshot_t snap;

    breath_zc_init(&state);
    state.raw_edges = UINT32_MAX - 1u;
    state.accepted_edges = UINT32_MAX - 1u;
    state.raw_periods = UINT32_MAX - 1u;
    state.accepted_periods = UINT32_MAX - 1u;
    breath_zc_feed(&state, 0u);
    breath_zc_feed(&state, 10000u);
    breath_zc_feed(&state, 20000u);
    breath_zc_snapshot(&state, 20000u, &snap);
    CHECK(snap.raw_edges == UINT32_MAX && snap.accepted_edges == UINT32_MAX);
    CHECK(snap.raw_periods == UINT32_MAX && snap.accepted_periods == UINT32_MAX);
    CHECK(snap.counter_overflow);
}

/* ---------------------------------------------------------------- strap */

static void test_strap_all_classes(void)
{
    static const uint8_t low_up[3] = {0, 0, 0};
    static const uint8_t low_down[3] = {0, 0, 0};
    static const uint8_t high_up[3] = {1, 1, 1};
    static const uint8_t high_down[3] = {1, 1, 1};
    static const uint8_t float_up[3] = {1, 1, 1};
    static const uint8_t float_down[3] = {0, 0, 0};
    static const uint8_t unstable_up_a[3] = {0, 1, 0};
    static const uint8_t unstable_down_a[3] = {0, 0, 0};
    static const uint8_t unstable_up_b[3] = {1, 1, 0};
    static const uint8_t unstable_down_b[3] = {1, 1, 1};
    static const uint8_t impossible_up[3] = {0, 0, 0};
    static const uint8_t impossible_down[3] = {1, 1, 1};
    static const uint8_t invalid_up[3] = {0, 2, 0};
    static const uint8_t invalid_down[3] = {0, 0, 0};

    CHECK(breath_strap_classify(low_up, low_down) == BREATH_STRAP_LOW);
    CHECK(breath_strap_classify(high_up, high_down) == BREATH_STRAP_HIGH);
    CHECK(breath_strap_classify(float_up, float_down) == BREATH_STRAP_FLOATING);
    CHECK(breath_strap_classify(unstable_up_a, unstable_down_a) == BREATH_STRAP_UNSTABLE);
    CHECK(breath_strap_classify(unstable_up_b, unstable_down_b) == BREATH_STRAP_UNSTABLE);
    CHECK(breath_strap_classify(impossible_up, impossible_down) == BREATH_STRAP_UNSTABLE);
    CHECK(breath_strap_classify(invalid_up, invalid_down) == BREATH_STRAP_UNSTABLE);
    CHECK(breath_strap_classify(NULL, low_down) == BREATH_STRAP_UNSTABLE);
}

/* ---------------------------------------------------------------- NTC */

/*
 * Contract: raw ADC above 0xFFD is an open thermistor and raw at or below 0x14 is a short (DragonBreath design values,
 * docs/hardware-breath.md). Defect: a moved threshold lets an open or shorted sensor pass as a valid reading during a
 * heater pulse. The expected boundaries are literals, independent of the production macros.
 */
static void test_ntc_raw_thresholds(void)
{
    CHECK(breath_ntc_classify_raw(0x0FFFu) == BREATH_NTC_FAULT_OPEN);
    CHECK(breath_ntc_classify_raw(0x0FFEu) == BREATH_NTC_FAULT_OPEN);
    CHECK(breath_ntc_classify_raw(0x0FFDu) == BREATH_NTC_FAULT_NONE);
    CHECK(breath_ntc_classify_raw(0x0800u) == BREATH_NTC_FAULT_NONE);
    CHECK(breath_ntc_classify_raw(0x0015u) == BREATH_NTC_FAULT_NONE);
    CHECK(breath_ntc_classify_raw(0x0014u) == BREATH_NTC_FAULT_SHORT);
    CHECK(breath_ntc_classify_raw(0x0000u) == BREATH_NTC_FAULT_SHORT);
}

static void test_divider_boundaries(void)
{
    double resistance = -1.0;

    CHECK(breath_ntc_resistance_ohm(1650u, 3300u, 33000u, &resistance));
    CHECK_NEAR(resistance, 33000.0, 1e-6);
    CHECK(breath_ntc_resistance_ohm(1100u, 3300u, 33000u, &resistance));
    CHECK_NEAR(resistance, 16500.0, 1e-6);
    CHECK(breath_ntc_resistance_ohm(0u, 3300u, 33000u, &resistance));
    CHECK_NEAR(resistance, 0.0, 1e-9);
    CHECK(!breath_ntc_resistance_ohm(3300u, 3300u, 33000u, &resistance)); /* mv at the supply */
    CHECK(!breath_ntc_resistance_ohm(3301u, 3300u, 33000u, &resistance)); /* mv above the supply */
    CHECK(!breath_ntc_resistance_ohm(1650u, 0u, 33000u, &resistance));    /* zero supply */
    CHECK(!breath_ntc_resistance_ohm(1650u, 3300u, 0u, &resistance));     /* zero reference */
    CHECK(!breath_ntc_resistance_ohm(1650u, 3300u, 33000u, NULL));
}

static void test_table_interpolation(void)
{
    double temperature = -1.0;
    breath_table_range_t range = BREATH_TABLE_UNKNOWN;

    CHECK(breath_ntc_temperature_c(198700.0, &temperature, &range));
    CHECK_NEAR(temperature, 12.0, 1e-9);
    CHECK(range == BREATH_TABLE_COLD_BOUND);
    CHECK(breath_ntc_temperature_c(200000.0, &temperature, &range));
    CHECK_NEAR(temperature, 12.0, 1e-9);
    CHECK(range == BREATH_TABLE_COLD_BOUND);
    CHECK(breath_ntc_temperature_c(189400.0, &temperature, &range));
    CHECK_NEAR(temperature, 13.0, 1e-9);
    CHECK(range == BREATH_TABLE_WITHIN);
    CHECK(breath_ntc_temperature_c(194050.0, &temperature, &range));
    CHECK_NEAR(temperature, 12.5, 1e-9);
    CHECK(range == BREATH_TABLE_WITHIN);
    CHECK(breath_ntc_temperature_c(100000.0, &temperature, &range));
    CHECK_NEAR(temperature, 27.0, 1e-9);
    CHECK(range == BREATH_TABLE_WITHIN);
    CHECK(breath_ntc_temperature_c(3400.0, &temperature, &range));
    CHECK_NEAR(temperature, 125.0, 1e-9);
    CHECK(range == BREATH_TABLE_HOT_BOUND);
    CHECK(breath_ntc_temperature_c(3399.0, &temperature, &range));
    CHECK_NEAR(temperature, 125.0, 1e-9);
    CHECK(range == BREATH_TABLE_HOT_BOUND);
    CHECK(breath_ntc_temperature_c(0.0, &temperature, &range));
    CHECK_NEAR(temperature, 125.0, 1e-9);
    CHECK(!breath_ntc_temperature_c(NAN, &temperature, &range));
    CHECK(!breath_ntc_temperature_c(-1.0, &temperature, &range));
    CHECK(!breath_ntc_temperature_c(100000.0, NULL, &range));
}

/** Builds one valid ADC input. */
static breath_adc_input_t make_input(uint8_t channel, uint16_t raw, uint32_t mv)
{
    breath_adc_input_t input; /* Input under construction. */

    memset(&input, 0, sizeof(input));
    input.channel = channel;
    input.gpio = channel;
    input.read_ok = true;
    input.calibration_ok = true;
    input.raw_valid = true;
    input.raw = raw;
    input.mv_valid = true;
    input.mv = mv;
    input.sample_us = 1000u;
    return input;
}

static void test_ntc_convert_success(void)
{
    breath_adc_input_t input = make_input(0, 0x800u, 1650u);
    breath_ntc_sample_t sample;

    breath_ntc_convert(&input, &sample);
    CHECK(sample.fault == BREATH_NTC_FAULT_NONE);
    CHECK(sample.raw_valid && sample.raw == 0x800u);
    CHECK(sample.mv_valid && sample.mv == 1650u);
    CHECK(sample.calibration_ok);
    CHECK(sample.sample_us == 1000u);
    CHECK(sample.role == BREATH_ADC_ROLE_ELEMENT);
    CHECK(sample.resistance_33000_ok && sample.resistance_82000_ok);
    CHECK_NEAR(sample.resistance_33000_ohm, 33000.0, 1e-6);
    CHECK_NEAR(sample.resistance_82000_ohm, 82000.0, 1e-6);
    CHECK(sample.temperature_33000_ok && sample.temperature_82000_ok);
    CHECK_NEAR(sample.temperature_33000_c, 54.1666667, 1e-5);
    CHECK_NEAR(sample.temperature_82000_c, 31.6, 1e-5);
    CHECK(sample.conservative_ok);
    /* Contract: with no known strap the estimate is the hotter reference. 1650 mV of a 3300 mV supply makes
     * R = Rref, so the 33 kOhm reference gives exactly 54.1666667 C. Defect: an unknown strap takes the colder
     * 82 kOhm estimate, 31.6 C. Why no stronger test: test_ntc_strap_reference checks only known straps, and this
     * literal is independent of the second output of the same call. */
    CHECK_NEAR(sample.conservative_temperature_c, 54.1666667, 1e-5);
    CHECK(sample.table_range == BREATH_TABLE_WITHIN);
}

/*
 * Contract: a known strap selects its own reference for the conservative estimate (82 kOhm strap: the 82 kOhm
 * estimate; 33 kOhm strap: the 33 kOhm one), and an unknown strap (0) takes the hotter one. Observed 2026-11-21: on the
 * 82 kOhm board the hotter rule read 49 C in 22.7 C room air, so the 40 C cooldown could never end. Defect: the strap is
 * ignored, or an unknown strap takes the colder estimate. Why no stronger test: test_ntc_convert_success covers only
 * the unknown strap. Expected values: 1650 mV of 3300 mV gives R = Rref, so 31.6 C (82 kOhm) and 54.1666667 C (33 kOhm).
 */
static void test_ntc_strap_reference(void)
{
    breath_adc_input_t input = make_input(0, 0x800u, 1650u);
    breath_ntc_sample_t sample;

    input.reference_ohm = 82000u;
    breath_ntc_convert(&input, &sample);
    CHECK(sample.conservative_ok);
    CHECK_NEAR(sample.conservative_temperature_c, 31.6, 1e-5);
    input.reference_ohm = 33000u;
    breath_ntc_convert(&input, &sample);
    CHECK_NEAR(sample.conservative_temperature_c, 54.1666667, 1e-5);
    input.reference_ohm = 0u;
    breath_ntc_convert(&input, &sample);
    CHECK_NEAR(sample.conservative_temperature_c, 54.1666667, 1e-5);
}

/* Contract: ADC channel 0 is the element and channel 1 the chamber (observed 2026-11-21: channel 0 rose 4 C on a 5 s pulse,
 * channel 1 under 0.5 C). Defect: the DragonBreath map (channel 1 element) returns. */
static void test_ntc_convert_channel1_role(void)
{
    breath_adc_input_t input = make_input(1, 0x800u, 1650u);
    breath_ntc_sample_t sample;

    breath_ntc_convert(&input, &sample);
    CHECK(sample.role == BREATH_ADC_ROLE_CHAMBER);
    CHECK(sample.channel == 1u && sample.gpio == 1u);
}

static void test_ntc_convert_faults(void)
{
    breath_adc_input_t input;
    breath_ntc_sample_t sample;

    input = make_input(0, 0x800u, 1650u);
    input.read_ok = false;
    breath_ntc_convert(&input, &sample);
    CHECK(sample.fault == BREATH_NTC_FAULT_READ_ERROR);

    input = make_input(0, 0x800u, 1650u);
    input.calibration_ok = false;
    breath_ntc_convert(&input, &sample);
    CHECK(sample.fault == BREATH_NTC_FAULT_CALIBRATION_ERROR);
    CHECK(!sample.resistance_33000_ok && !sample.resistance_82000_ok);

    input = make_input(0, 0x0FFEu, 1650u);
    breath_ntc_convert(&input, &sample);
    CHECK(sample.fault == BREATH_NTC_FAULT_OPEN);

    input = make_input(1, 0x14u, 1650u);
    breath_ntc_convert(&input, &sample);
    CHECK(sample.fault == BREATH_NTC_FAULT_SHORT);

    input = make_input(0, 0x800u, 3300u);
    breath_ntc_convert(&input, &sample);
    CHECK(sample.fault == BREATH_NTC_FAULT_CONVERSION_ERROR);
    CHECK(!sample.resistance_33000_ok);

    input = make_input(0, 0x800u, 3301u);
    breath_ntc_convert(&input, &sample);
    CHECK(sample.fault == BREATH_NTC_FAULT_CONVERSION_ERROR);

    input = make_input(0, 0x800u, 1650u);
    input.raw_valid = false;
    breath_ntc_convert(&input, &sample);
    CHECK(sample.fault == BREATH_NTC_FAULT_READ_ERROR);

    input = make_input(0, 0x800u, 1650u);
    input.mv_valid = false;
    breath_ntc_convert(&input, &sample);
    CHECK(sample.fault == BREATH_NTC_FAULT_READ_ERROR);
}

int main(void)
{
    RUN(test_zero_cross_empty_and_first_edge);
    RUN(test_zero_cross_50hz);
    RUN(test_zero_cross_60hz);
    RUN(test_zero_cross_bounce);
    RUN(test_zero_cross_long_gap);
    RUN(test_zero_cross_counter_saturation);
    RUN(test_strap_all_classes);
    RUN(test_ntc_raw_thresholds);
    RUN(test_divider_boundaries);
    RUN(test_table_interpolation);
    RUN(test_ntc_convert_success);
    RUN(test_ntc_strap_reference);
    RUN(test_ntc_convert_channel1_role);
    RUN(test_ntc_convert_faults);
    REPORT();
}
