/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Breath input adapter: ADC1 channels 0 and 1 with curve-fitting calibration, the reference-resistor strap
 * test, the four button edge counters, and the zero-cross statistics. It owns no task; the control owner calls
 * breath_inputs_sample() every 20 ms.
 * Owner: Breath product. Contract: contract.md sections 6.4 and 7.1, amendment A1.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#include "breath_types.h"

/** Initializes the ADC unit and calibration, runs the strap test, and installs the button and zero-cross ISRs. */
esp_err_t breath_inputs_init(void);
/** Reads both ADC channels at now_us, converts both thermistors, and fills the sample fields of out. */
void breath_inputs_sample(uint64_t now_us, breath_inputs_t *out);
/** Copies the strap test result captured at init. */
void breath_inputs_strap(breath_strap_report_t *out);
/** Copies the four button records. */
void breath_inputs_buttons(breath_button_report_t out[BREATH_BUTTON_COUNT]);
/** Copies the zero-cross statistics. */
void breath_inputs_zero_cross(uint64_t now_us, breath_zc_snapshot_t *out);
