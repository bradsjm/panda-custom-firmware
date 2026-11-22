/*
 * SPDX-FileCopyrightText: 2026 Jonathan Bradshaw
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
/**
 * Pure safety admission and stop decision of the Breath heater (system contract 3). It receives copied sensor,
 * printer, and readiness values and returns one decision: inhibit code, latch, and heat permission. No ESP-IDF
 * type, no clock read, no detector evidence. Hardware covers the thermal protection: a bonded thermal cutoff, a
 * self-limiting PTC, and a fuse. This unit covers only what the firmware can lose control of: sample validity,
 * staleness, and output readiness.
 * Owner: Breath product, Slice C. Contract: system contract 3.1-3.4 and 10.2.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "breath_types.h"

/** Safety state that survives between passes. A fault stays latched until the operator takes the unit off. */
typedef struct {
    bool latched;                 /**< A fault is latched. */
    breath_fault_code_t fault;    /**< Latched fault, the first cause of this operation. */
    breath_inhibit_code_t inhibit;/**< Inhibit code of the latest pass. */
} breath_safety_state_t;

/** One safety decision. */
typedef struct {
    bool inhibit;                  /**< An inhibit blocks heating. */
    breath_inhibit_code_t inhibit_code; /**< First inhibit code. */
    bool heat_allowed;             /**< Both channel values are usable and no fault is latched. */
    bool latch_new;                /**< A new fault was latched this pass. */
    breath_fault_code_t fault;     /**< Latched fault, BREATH_FAULT_CODE_NONE when none. */
} breath_safety_out_t;

/** Inputs of one safety pass. */
typedef struct {
    const breath_sensor_view_t *chamber;   /**< Chamber view. */
    const breath_sensor_view_t *element;   /**< Element view. */
    const breath_printer_view_t *printer;  /**< Printer view, NULL when none. */
    bool heater_commanded;  /**< The applied heater level is high. */
    bool blower_commanded;  /**< The applied blower level is high. */
    bool enabled;           /**< The operator enabled state. A disabled unit inhibits but never latches. */
    bool strap_ok;          /**< The reference strap is valid. */
    bool driver_ok;         /**< No output-driver fault is latched. */
    bool owner_ok;          /**< The output owner and its watchdog are available. */
    bool ota_active;        /**< OTA closed heater admission. */
} breath_safety_inputs_t;

/** Fills the state and the decision with the safe refused result: inhibit not_ready, no heat. */
void breath_safety_init(breath_safety_state_t *state, breath_safety_out_t *out);
/**
 * Runs one safety pass over the copied sensor, printer, and readiness values. A latched fault always refuses heat
 * and presents its first cause. Sensor, staleness, and invalid-value faults latch only while enabled; while
 * disabled they are a current inhibit. A cold table bound, an invalid strap, OTA, and a printer hold inhibit
 * without a latch. Driver and owner readiness faults always latch.
 */
void breath_safety_step_ex(breath_safety_state_t *state, const breath_safety_inputs_t *inputs, uint64_t now_us,
                           breath_safety_out_t *out);
/** Clears the latch and the inhibit. The caller has already taken the unit off and stopped the heater. */
void breath_safety_clear(breath_safety_state_t *state);
