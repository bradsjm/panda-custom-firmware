/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure sensor logic of the Panda Breath: strap classification, raw thermistor fault classification, divider
 * conversion, and the DragonBreath table estimate. Standard C only; the host suite links this unit without ESP-IDF.
 * Owner: Breath product. Contract: contract.md sections 6.4, 7.1, and 8.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "breath_types.h"

/**
 * Classifies one strap test. Stable (0,0) is low, stable (1,1) is high, stable (1,0) is floating, and any
 * inconsistent sample set is unstable.
 */
breath_strap_class_t breath_strap_classify(const uint8_t up[BREATH_STRAP_SAMPLES],
                                           const uint8_t down[BREATH_STRAP_SAMPLES]);

/** Returns the divider reference in ohms, or zero to inhibit heating on an unknown strap. */
uint32_t breath_strap_reference_ohm(breath_strap_class_t classification);

/** Classifies one raw ADC reading as open, short, or neither. The thresholds are DragonBreath design values. */
breath_ntc_fault_t breath_ntc_classify_raw(uint16_t raw);

/**
 * Converts one calibrated divider voltage to a resistance: R = Rref * mv / (supply_mv - mv). Returns false for a
 * zero supply, a zero reference, an invalid voltage range, or a non-finite result.
 */
bool breath_ntc_resistance_ohm(uint32_t mv, uint32_t supply_mv, uint32_t reference_ohm, double *out_ohm);

/**
 * Converts a resistance in Ohms through the 114-entry DragonBreath table with linear interpolation. Reports 12 C
 * and 125 C as bounds. Returns false for a non-finite or negative resistance.
 */
bool breath_ntc_temperature_c(double resistance_ohm, double *out_c, breath_table_range_t *out_range);

/** Converts one ADC read into both reference estimates, the hotter estimate, the fault, and the table range. */
void breath_ntc_convert(const breath_adc_input_t *input, breath_ntc_sample_t *out);

/**
 * Builds the pure sensor view of one converted sample. raw_c is the unadjusted estimate and c adds offset_c.
 * Validity and the table range stay those of the raw sample. A NULL sample returns the zeroed view.
 */
breath_sensor_view_t breath_sensor_view(const breath_ntc_sample_t *ntc, double offset_c, uint64_t now_us);
/** Selects physical channels before applying role offsets. An unknown assignment invalidates both views. */
void breath_sensor_views(const breath_ntc_sample_t samples[2], uint8_t element_gpio,
                         const breath_settings_t *settings, uint64_t now_us,
                         breath_sensor_view_t *element, breath_sensor_view_t *chamber);
