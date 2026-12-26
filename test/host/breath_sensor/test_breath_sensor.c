/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/*
 * Host tests for products/breath/main/breath_sensor_logic.c.
 *
 * Contract under test: contract.md sections 6.4, 7.1, and 8. The suite covers every strap class, divider
 * boundaries, table interpolation and bounds, raw open/short thresholds, calibration and conversion faults, the
 * strap-selected estimate and hotter fallback, and the per-channel calibration offset of the sensor view.
 *
 * Defect it detects: a wrong strap verdict, a divider that divides by zero or accepts mv above the supply, a table
 * index or interpolation error, an open/short threshold shifted by one count, a conversion fault that is reported
 * as success, a wrong reference for a floating or unstable strap, or a calibration offset that is ignored
 * or lowers the cutoff guard.
 *
 * Why no stronger test covers it: the hardware cannot be driven from the host. The ADC and the strap pull-ups need
 * the board; this suite proves the arithmetic and classification that the adapter feeds. Actual thermistor
 * identity remains a hardware check.
 */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "breath_sensor_logic.h"

#include "test.h"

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

    /* An unstable test must not supply a reference, even though conversion can display estimates. */
    CHECK(breath_strap_reference_ohm(BREATH_STRAP_LOW) == 82000u);
    CHECK(breath_strap_reference_ohm(BREATH_STRAP_HIGH) == 33000u);
    CHECK(breath_strap_reference_ohm(BREATH_STRAP_UNSTABLE) == 0u);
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
    CHECK(sample.channel == 0 && sample.gpio == 0);
    CHECK(sample.resistance_33000_ok && sample.resistance_82000_ok);
    CHECK_NEAR(sample.resistance_33000_ohm, 33000.0, 1e-6);
    CHECK_NEAR(sample.resistance_82000_ohm, 82000.0, 1e-6);
    CHECK(sample.temperature_33000_ok && sample.temperature_82000_ok);
    CHECK_NEAR(sample.temperature_33000_c, 54.1666667, 1e-5);
    CHECK_NEAR(sample.temperature_82000_c, 31.6, 1e-5);
    CHECK(sample.conservative_ok);
    CHECK(sample.table_range == BREATH_TABLE_WITHIN);
}

/*
 * Contract: a known strap selects its own reference for the conservative estimate (82 kOhm strap: the 82 kOhm
 * estimate; 33 kOhm strap: the 33 kOhm one), and an unknown strap (0) takes the hotter one. Observed 2026-11-21: on the
 * 82 kOhm board the hotter rule read 49 C in 22.7 C room air, so the 40 C cooldown could never end. Defect: the strap is
 * ignored, or an unknown strap takes the colder estimate. Why no stronger test: this is the only case that sets
 * reference_ohm; test_ntc_convert_success leaves it at 0 and checks the conversion metadata and faults instead.
 * Expected values: 1650 mV of 3300 mV gives R = Rref, so 31.6 C (82 kOhm) and 54.1666667 C (33 kOhm).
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

    /* Blue's floating strap needs a nonzero reference. The hotter fallback alone gives the
     * same display but inhibits heat, so classification and temperature checks alone miss it. */
    input.mv = 2519u;
    input.reference_ohm = breath_strap_reference_ohm(BREATH_STRAP_FLOATING);
    CHECK(input.reference_ohm == 33000u);
    breath_ntc_convert(&input, &sample);
    CHECK(sample.conservative_ok && sample.table_range == BREATH_TABLE_WITHIN);
    CHECK_NEAR(sample.conservative_temperature_c, 25.6, 0.05);
}

/* Contract: ADC channel 0 is the element and channel 1 the chamber (observed 2026-11-21: channel 0 rose 4 C on a 5 s pulse,
 * channel 1 under 0.5 C). Defect: the DragonBreath map (channel 1 element) returns. */
static void test_ntc_convert_channel1(void)
{
    breath_adc_input_t input = make_input(1, 0x800u, 1650u);
    breath_ntc_sample_t sample;

    breath_ntc_convert(&input, &sample);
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

/*
 * Contract: breath_sensor_view adds the per-channel calibration offset to the unadjusted estimate and keeps raw_c,
 * validity, and the table range from the raw sample. Defect: an ignored offset, an offset applied to raw_c, validity
 * recomputed from the calibrated value, or a NULL sample that returns a usable view. Why no stronger test: the owner and the safety suite call the
 * function through contexts that never vary the offset, so only this suite pins the offset arithmetic.
 */
static void test_sensor_view_offset(void)
{
    breath_adc_input_t input = make_input(0, 0x800u, 1650u);
    breath_ntc_sample_t sample;
    breath_sensor_view_t v;

    input.reference_ohm = 33000u;
    breath_ntc_convert(&input, &sample);
    CHECK_NEAR(sample.conservative_temperature_c, 54.1666667, 1e-5);

    v = breath_sensor_view(&sample, 2.0, sample.sample_us + 40000u);
    CHECK(v.raw_valid && v.calibrated_valid && v.valid);
    CHECK_NEAR(v.raw_c, 54.1666667, 1e-5);
    CHECK_NEAR(v.c, 56.1666667, 1e-5);
    CHECK(v.age_ms == 40u);
    CHECK(v.table_range == BREATH_TABLE_WITHIN);

    v = breath_sensor_view(&sample, -2.0, sample.sample_us + 40000u);
    CHECK_NEAR(v.raw_c, 54.1666667, 1e-5);
    CHECK_NEAR(v.c, 52.1666667, 1e-5);

    sample.fault = BREATH_NTC_FAULT_OPEN;
    v = breath_sensor_view(&sample, 0.0, sample.sample_us);
    CHECK(v.valid == false);
    CHECK(v.fault == BREATH_NTC_FAULT_OPEN);

    v = breath_sensor_view(NULL, 1.0, 0u);
    CHECK(v.valid == false && v.raw_valid == false && v.calibrated_valid == false);
    CHECK(v.raw_c == 0.0 && v.c == 0.0);
}

/** Distinct values expose a reversed role, a misplaced offset, or a fault tied to the wrong channel. */
static void test_sensor_map(void)
{
    breath_ntc_sample_t samples[2] = {0};
    breath_settings_t settings = {.off_element_c = 2, .off_chamber_c = -1};
    breath_sensor_view_t element, chamber;

    samples[0].conservative_ok = samples[1].conservative_ok = true;
    samples[0].conservative_temperature_c = 25;
    samples[1].conservative_temperature_c = 45;
    breath_sensor_views(samples, 0, &settings, 0, &element, &chamber);
    CHECK(element.valid && element.c == 27 && chamber.valid && chamber.c == 44);
    breath_sensor_views(samples, 1, &settings, 0, &element, &chamber);
    CHECK(element.valid && element.c == 47 && chamber.valid && chamber.c == 24);
    samples[1].fault = BREATH_NTC_FAULT_OPEN;
    breath_sensor_views(samples, 1, &settings, 0, &element, &chamber);
    CHECK(!element.valid && element.fault == BREATH_NTC_FAULT_OPEN && chamber.valid);
    breath_sensor_views(samples, UINT8_MAX, &settings, 0, &element, &chamber);
    CHECK(!element.valid && !chamber.valid);
}

int main(void)
{
    RUN(test_strap_all_classes);
    RUN(test_ntc_raw_thresholds);
    RUN(test_divider_boundaries);
    RUN(test_table_interpolation);
    RUN(test_ntc_convert_success);
    RUN(test_ntc_strap_reference);
    RUN(test_ntc_convert_channel1);
    RUN(test_sensor_map);
    RUN(test_ntc_convert_faults);
    RUN(test_sensor_view_offset);
    REPORT();
}
