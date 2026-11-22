/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Panda Breath output driver: boot-safe pin setup, the only normal GPIO writer, the 1 ms hardware deadline ISR,
 * and the fail-off paths. The control task requests levels through breath_effects_t; no other module writes an
 * output GPIO.
 * Owner: Breath product. Contract: contract.md sections 6.1, 6.2, 6.5, and 6.6, amendment A4.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#include "breath_types.h"

/**
 * Sets GPIO18, GPIO3, and the four LEDs off as the first application action. Captures the GPIO18 input-enable
 * state, the pre-change input bit, and the level before output setup. Returns false when a pin configuration
 * failed; app_main must then return without starting the firmware.
 */
bool breath_outputs_boot_safe(void);
/**
 * Creates and starts the free-running 1 MHz GPTimer with a 1 ms IRAM-safe alarm. A failure permanently disables
 * heater admission for this boot. Call after breath_outputs_boot_safe() and before pd_start().
 */
esp_err_t breath_outputs_init(void);
/** Shutdown handler: drives the heater low first, then the LEDs. Leaves a running blower high. */
void breath_outputs_shutdown(void);
/** Forces every output low. Best effort; never allocates, never logs, never waits. */
void breath_outputs_failoff_iram(void);
/**
 * Drives the heater low and clears its deadline while the blower and the LEDs keep their state. The owner uses it
 * when the final arm check refuses a heater-on write, so a refused arm never grows into a blower stop (finding F5).
 */
void breath_outputs_heater_off_iram(void);
/** Returns true when the deadline timer runs. */
bool breath_outputs_deadline_ready(void);
/** Returns the current kill generation. */
uint32_t breath_outputs_kill_generation(void);
/**
 * Invalidates the armed heater deadline and drives the heater and the LEDs low immediately. Preserves a running
 * blower. Called at the OTA start before the owner acknowledgement.
 */
void breath_outputs_bump_kill(void);
/** Arms the sample-staleness bound of the deadline ISR. Zero means no valid sample. */
void breath_outputs_set_sample_valid(uint64_t valid_until_us);
/** Returns the time the deadline ISR drove an armed heater low on its own, or 0 when it did not since the last arm. */
uint64_t breath_outputs_heater_forced_off_us(void);
/**
 * Consumes the ISR heater-off record. Returns its sequence, 0 when there is none, and copies the physical off time.
 * The owner calls this once at the start of a pass; a renewed arm never clears an unconsumed record.
 */
uint32_t breath_outputs_consume_heater_forced_off(uint64_t *off_us);
/** Returns the GPIO18 entry state captured by breath_outputs_boot_safe(). */
breath_gpio18_entry_t breath_outputs_entry_state(void);
/**
 * Applies the requested levels of one effect set. A heater-on request arms the deadline and performs the final
 * kill-generation check and the GPIO write in one short critical section. Returns ESP_ERR_INVALID_STATE when
 * the arm was refused, or a driver error from a GPIO call. On a driver error, *failed names the first output group
 * whose write failed, so the caller can keep cooling for a heater or LED failure (finding S4).
 */
esp_err_t breath_outputs_apply(const breath_effects_t *effects, uint64_t now_us, breath_output_fault_t *failed);
